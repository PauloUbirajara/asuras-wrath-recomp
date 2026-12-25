package org.asurawrath.recompiled

import android.util.Log
import android.Manifest
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.graphics.Typeface
import android.hardware.input.InputManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import android.text.format.DateFormat
import android.text.format.Formatter
import com.google.android.material.checkbox.MaterialCheckBox
import android.util.TypedValue
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.LayoutInflater
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.CheckBox
import android.widget.CompoundButton
import android.widget.ImageButton
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.appcompat.app.AppCompatDelegate
import androidx.appcompat.widget.TooltipCompat
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import androidx.core.os.LocaleListCompat
import androidx.core.view.GravityCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.core.view.isVisible
import androidx.core.widget.NestedScrollView
import androidx.drawerlayout.widget.DrawerLayout
import com.google.android.material.chip.Chip
import com.google.android.material.chip.ChipGroup
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.materialswitch.MaterialSwitch
import com.google.android.material.progressindicator.LinearProgressIndicator
import com.google.android.material.slider.Slider
import com.google.android.material.textfield.MaterialAutoCompleteTextView
import com.google.android.material.textfield.TextInputEditText
import com.google.android.material.textfield.TextInputLayout
import androidx.core.widget.doAfterTextChanged
import java.io.DataInputStream
import java.io.File
import java.io.FileInputStream
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import java.io.InputStream
import java.io.RandomAccessFile
import java.util.Locale

/**
 * The launcher on Android, laid out as the desktop one: a sidebar with the
 * pages and Play (a drawer behind the menu button in portrait), the page on
 * the parchment panel. A page with sections lists them first (each with a
 * line of its state); a section then shows alone, the title a breadcrumb
 * back to the list (Game data › Shader cache). Pages, as the desktop's:
 *
 *   Game data   Folders, Shader cache (built here by ShaderBuildService or
 *               imported), Saves, Logs; Traces and Progress listed, not yet
 *               on Android
 *   Controls    Test (the controller live, vibration, deadzones), Controller
 *               (button prompts, menu button, Turbo, the button remap), Controller setup (ControllerSetup:
 *               what the game reads from each control), Touch controls
 *               (TouchControlsView), Touch layout (TouchLayoutActivity)
 *   Settings    System (language: also this launcher's), Display, Enhancements,
 *               GPU driver (Snapdragon phones: GpuDrivers), Backup, Advanced
 *               (environment variables for the game: launcher.cfg env.NAME=value)
 *   About       the build, this device (Copy), the notice
 *
 * It edits launcher.cfg (LauncherConfig) and starts GameActivity. In game,
 * Back opens it again (InGameMenuActivity): the game's own menu, as there is
 * no other on Android.
 */
open class LauncherActivity : AppCompatActivity() {

    /** InGameMenuActivity: over the running game (Resume, Restart, Quit; no shader build). */
    protected open val inGame = false

    private lateinit var folders: AppFolders
    private lateinit var config: LauncherConfig
    private lateinit var drivers: GpuDrivers
    private var binding = false  // filling the views: their listeners don't save
    private var drawer: DrawerLayout? = null  // in game only (the split layout has none)
    /**
     * Before Play: the landscape layout (activity_launcher_split.xml), the
     * menu on the right in place of the drawer. In game: the drawer layout.
     */
    private val split get() = !inGame && launcherTheme.split
    /** Split: the menu shown on the right (Menu in the breadcrumb), not a page. */
    private var menuShown = false
    /** The launcher's zoom (launcher.cfg ui_zoom, as the desktop's − 100% +) when it opened: the density's, set in attachBaseContext. */
    private var uiZoom = 100
    /** The zoom shown: uiZoom, or one picked since (the content scaled, ZoomFrame, until the next start). */
    private var shownZoom = 100
    /** Settings › System › Theme (LauncherTheme.kt), read in attachBaseContext. */
    private var launcherTheme: LauncherTheme = ParchmentTheme
    private lateinit var zoomFrame: ZoomFrame

    /**
     * A section of a page: its view, its name; `enabled` false: listed, greyed
     * (not on Android yet). Each says what its list row reads and what it
     * reloads when shown (and when the settings are bound again, unless
     * [refreshOnBind] is false).
     */
    private enum class Section(val view: Int, val title: Int, val enabled: Boolean = true) {
        FOLDERS(R.id.section_folders, R.string.section_folders) {
            override fun summary(a: LauncherActivity) = with(a) {
                if (!filesChosen()) getString(R.string.files_not_chosen_short) else gameFolder()?.let {
                    if (gameFound()) getString(R.string.summary_game, it.name) else getString(R.string.game_missing_short)
                } ?: getString(R.string.game_not_chosen)
            }
        },
        DLC(R.id.section_dlc, R.string.section_dlc) {
            override fun summary(a: LauncherActivity) = with(a) {
                if (DlcInstallService.status.state == JobState.RUNNING) {
                    DlcInstallService.statusText(this, DlcInstallService.status)
                } else {
                    Dlc.scan(folders.files(config)).let { all ->
                        getString(R.string.dlc_summary, all.count { it.state == Dlc.State.INSTALLED }, all.size)
                    }
                }
            }
            override fun refresh(a: LauncherActivity) = a.refreshDlc()
            override val refreshOnBind get() = false
        },
        SHADERS(R.id.section_shaders, R.string.section_shaders) {
            override fun summary(a: LauncherActivity) = with(a) {
                if (ShaderBuildService.status.state == JobState.RUNNING) {
                    ShaderBuildService.statusText(this, ShaderBuildService.status)
                } else {
                    shaderText(shaderState(folders.shaderCache(config)))
                }
            }
        },
        SAVES(R.id.section_saves, R.string.section_saves) {
            override fun summary(a: LauncherActivity) = with(a) {
                scanSaves().maxByOrNull { it.modified }?.let {
                    getString(R.string.summary_saves, DateFormat.getDateFormat(this).format(it.modified) + " " +
                        DateFormat.getTimeFormat(this).format(it.modified))
                } ?: getString(R.string.saves_none_short)
            }
            override fun refresh(a: LauncherActivity) = a.refreshSaves()
        },
        REPORT(R.id.section_report, R.string.section_report) {
            override fun summary(a: LauncherActivity) = with(a) {
                getString(R.string.summary_report)
            }
            override fun refresh(a: LauncherActivity) = a.refreshReport()
        },
        LOGS(R.id.section_logs, R.string.section_logs) {
            override fun summary(a: LauncherActivity) = with(a) {
                logFiles().size.let { resources.getQuantityString(R.plurals.summary_logs, it, it) }
            }
            override fun refresh(a: LauncherActivity) = a.refreshLogs()
        },
        TRACES(R.id.section_traces, R.string.section_traces) {
            override fun summary(a: LauncherActivity) = with(a) {
                traceFiles().size.let {
                    if (it == 0) getString(R.string.traces_none) else resources.getQuantityString(R.plurals.summary_traces, it, it)
                }
            }
            override fun refresh(a: LauncherActivity) = a.refreshTraces()
        },
        PROGRESS(R.id.section_progress, R.string.section_progress) {
            override fun summary(a: LauncherActivity) = with(a) {
                shownProgress()?.let { progress ->
                    val (cleared, total) = episodeCount(progress, episodes())
                    if (total > 0) getString(R.string.episodes_cleared, cleared, total)
                    else getString(R.string.battle_points_value, progress.battlePoints)
                } ?: getString(R.string.saves_none_short)
            }
            override fun refresh(a: LauncherActivity) = a.refreshProgress()
        },
        TEST(R.id.section_test, R.string.section_test) {
            override fun summary(a: LauncherActivity) = with(a) {
                PadState.connectedPad()?.let { getString(R.string.pad_connected, it.name) }
                    ?: getString(R.string.pad_none_short)
            }
            override fun refresh(a: LauncherActivity) = a.refreshPad()
        },
        CONTROLLER(R.id.section_controller, R.string.section_controller) {
            override fun summary(a: LauncherActivity) = with(a) {
                if (a::remap.isInitialized) getString(R.string.summary_controller, remap.menuLabel(PadState.menuButtons(config)))
                    else getString(R.string.menu_button)
            }
        },
        TOUCH(R.id.section_touch, R.string.section_touch) {
            override fun summary(a: LauncherActivity) = with(a) {
                touchSummary()
            }
        },
        SETUP(R.id.section_setup, R.string.section_setup) {
            override fun summary(a: LauncherActivity) = with(a) {
                setups.count().let {
                    if (it == 0) getString(R.string.setup_none) else resources.getQuantityString(R.plurals.setup_some, it, it)
                }
            }
            override fun refresh(a: LauncherActivity) = a.setup.refresh()
        },
        EXTRAS(R.id.section_extras, R.string.section_extras) {
            override fun summary(a: LauncherActivity) = with(a) {
                getString(R.string.summary_extras,
                    PadStyle.of(config).title,
                    PadState.NAMES.filter { it in turboSet() }.joinToString(", ") { it.uppercase() }
                        .ifEmpty { getString(R.string.turbo_off) })
            }
        },
        SYSTEM(R.id.section_system, R.string.section_system) {
            override fun summary(a: LauncherActivity) = with(a) {
                languageName()
            }
        },
        DISPLAY(R.id.section_display, R.string.section_display) {
            override fun summary(a: LauncherActivity) = with(a) {
                getString(R.string.summary_display, renderPercentText(),
                    getString(aspectName(config["aspect"] ?: "widescreen")))
            }
        },
        GRAPHICS(R.id.section_graphics, R.string.section_graphics) {
            override fun summary(a: LauncherActivity) = with(a) {
                graphicsSummary()
            }
        },
        ENHANCEMENTS(R.id.section_enhancements, R.string.section_enhancements) {
            override fun summary(a: LauncherActivity) = with(a) {
                config.int("fps_cap", 30).let {
                    getString(R.string.summary_enhancements, if (it == 0) getString(R.string.fps_unlimited) else it.toString())
                }
            }
        },
        GPU(R.id.section_gpu, R.string.gpu_driver) {  // Android only; listed where GpuDrivers.supported
            override fun summary(a: LauncherActivity) = with(a) {
                currentDriverLabel()
            }
        },
        BACKUP(R.id.section_backup, R.string.section_backup) {
            override fun summary(a: LauncherActivity) = with(a) {
                getString(R.string.summary_backup)
            }
            override fun refresh(a: LauncherActivity) = a.refreshBackup()
            override val refreshOnBind get() = false
        },
        ADVANCED(R.id.section_advanced, R.string.section_advanced) {
            override fun summary(a: LauncherActivity) = with(a) {
                config.withPrefix(ENV_PREFIX).size.let {
                    if (it == 0) getString(R.string.summary_advanced_none)
                    else resources.getQuantityString(R.plurals.summary_advanced, it, it)
                }
            }
            override fun refresh(a: LauncherActivity) = a.refreshEnv()
            override val refreshOnBind get() = false
        },
        ;

        /** Its line in the page's list. */
        abstract fun summary(a: LauncherActivity): String?
        /** Shown: what it shows read again. */
        open fun refresh(a: LauncherActivity) {}
        /** Read again too when the settings are bound again. */
        open val refreshOnBind get() = true
    }

    private enum class Page(val menu: Int, val title: Int, val sections: List<Section>, val view: Int = 0) {
        GAME(R.id.menu_game, R.string.page_game,
            listOf(Section.FOLDERS, Section.DLC, Section.SHADERS, Section.SAVES, Section.PROGRESS)),
        CONTROLS(R.id.menu_controls, R.string.page_controls, listOf(Section.TEST, Section.CONTROLLER, Section.SETUP, Section.TOUCH, Section.EXTRAS)),
        ACHIEVEMENTS(R.id.menu_achievements, R.string.page_achievements, emptyList(), R.id.page_achievements),
        SETTINGS(R.id.menu_settings, R.string.page_settings, listOf(Section.SYSTEM, Section.DISPLAY, Section.GRAPHICS, Section.ENHANCEMENTS, Section.GPU, Section.BACKUP, Section.ADVANCED)),
        REPORT(R.id.menu_report, R.string.page_report, listOf(Section.REPORT, Section.LOGS, Section.TRACES)),
        ABOUT(R.id.menu_about, R.string.page_about, emptyList(), R.id.page_about),
    }
    private var page = Page.GAME
    private var lastBack = 0L  // the last Back that only warned (press twice to leave)
    private var section: Section? = null
    private val summaries = HashMap<Section, TextView>()  // the list's state lines

    private val pad = PadState()
    private val inputListener = object : InputManager.InputDeviceListener {
        override fun onInputDeviceAdded(deviceId: Int) = refreshPad()
        override fun onInputDeviceRemoved(deviceId: Int) {
            if (pad.device?.id == deviceId) pad.device = null
            refreshPad()
        }
        override fun onInputDeviceChanged(deviceId: Int) = refreshPad()
    }

    private val pickGame = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let { folderPicked(it, files = false) }
    }
    private val pickFiles = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let { folderPicked(it, files = true) }
    }
    private val pickShaders = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::importShaders)
    }
    private val pickIso = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::extractIso)
    }
    private val pickDlc = registerForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris ->
        if (uris.isNotEmpty()) addDlc(uris)
    }
    private val pickDriver = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::installDriver)
    }
    private val importSettingsFrom = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::importPicked)
    }
    private val exportBackupTo = registerForActivityResult(
        ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        uri?.let(::exportBackup)
    }
    private val pickSave = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let(::importSaveFrom)
    }
    private val pickTouchSkin = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::importTouchSkin)
    }

    /**
     * Every dialog here: Guide is handled in a dialog too (its own window,
     * which the activity's dispatchKeyEvent never sees), or Android turns it
     * into its fallback key (Home on some phones) and leaves the game.
     */
    private fun dialog(): MaterialAlertDialogBuilder = MaterialAlertDialogBuilder(this)
        .setOnKeyListener { _, code, _ -> code == KeyEvent.KEYCODE_BUTTON_MODE }

    // The zoom scales the density: every dp and sp of the launcher's views.
    // Only densityDpi is overridden, so rotation still updates the rest.
    override fun attachBaseContext(newBase: Context) {
        val saved = try { LauncherConfig.load(AppFolders(newBase).config) } catch (e: Exception) { null }
        launcherTheme = LauncherThemes.of(saved?.get("theme"))
        uiZoom = try {
            saved?.int("ui_zoom", 100) ?: 100
        } catch (e: Exception) { 100 }.let { (it + 5) / 10 * 10 }.coerceIn(ZOOM_MIN, ZOOM_MAX)
        shownZoom = uiZoom
        if (uiZoom == 100) return super.attachBaseContext(newBase)
        val override = Configuration().apply {
            densityDpi = newBase.resources.configuration.densityDpi * uiZoom / 100
        }
        super.attachBaseContext(newBase.createConfigurationContext(override))
    }

    /** The screen's width in the launcher's (zoomed) dp. */
    private val screenWidthDp get() = resources.configuration.screenWidthDp * 100 / shownZoom

    override fun onCreate(savedInstanceState: Bundle?) {
        // The theme's colours (the lc_* attributes) before any view or the window.
        theme.applyStyle(launcherTheme.palette, true)
        super.onCreate(savedInstanceState)
        Achievements.listDir = File(cacheDir, "achievements")  // the game writes it there (its AchievementCacheDir)
        folders = AppFolders(this)
        GameProgress.translations = folders::translation
        folders.prepare()
        drivers = GpuDrivers(this)
        // Imported settings the last run didn't get going with: the previous ones back.
        val putBack = ImportGuard.restoreIfFailed(folders.config)
        config = LauncherConfig.load(folders.config)
        // Settings › System › Start the game directly: decided by each new
        // launcher the app's icon opens. Not per process: after Back the
        // process often stays cached, and the next open found it already used.
        // A recreated launcher (language, rotation, a restored task) keeps the
        // decision; the menu over the game never starts one.
        if (savedInstanceState == null && !inGame) {
            autoStart = config.bool("skip_launcher", false) &&
                intent?.action == Intent.ACTION_MAIN && intent.hasCategory(Intent.CATEGORY_LAUNCHER)
        }
        // The launcher's language is the game's (Settings › System); set
        // again at each start (Android before 13 doesn't keep it).
        applyLanguage()
        // Before Play: landscape, the menu beside the page. In game: the menu button and drawer.
        // In a ZoomFrame: a new zoom scales it at once, as the desktop's, without opening again.
        zoomFrame = ZoomFrame(this)
        layoutInflater.inflate(if (split) R.layout.activity_launcher_split else R.layout.activity_launcher, zoomFrame)
        setContentView(zoomFrame)
        if (inGame) overGame()
        // The page on the parchment image, or (the Dark theme) the panel's plain colour.
        if (!inGame) findViewById<PanelLayout>(R.id.panel).plain = !launcherTheme.parchment
        // Before Play too: the whole screen, no status or navigation bar.
        if (!inGame) hideSystemBars()
        if (!inGame && savedInstanceState == null) showSplash()
        LauncherArt.applyFonts(window.decorView)
        LauncherArt.bitmap(this, "logo.png")?.let { findViewById<ImageView>(R.id.logo).setImageBitmap(it) }
        // A light menu side: the logo's white ink dark.
        if (launcherTheme.darkLogo && !inGame) {
            findViewById<ImageView>(R.id.logo).setColorFilter(themeColor(this, R.attr.lc_sidebar_text), android.graphics.PorterDuff.Mode.SRC_IN)
        }
        setUpZoom()
        setUpControls()  // before the pages: showing one stops the controls' listening
        setUpNav()
        // Progress's pictures and the game's cursor, if the game folder is known.
        extractPictures()
        setUpPages(savedInstanceState)
        setUpSettings()
        setUpAbout()
        setUpFiles()
        if (putBack) toast(getString(R.string.backup_import_put_back))
        // A few seconds up with these settings: an import's guard is done.
        window.decorView.postDelayed({ if (!isDestroyed) ImportGuard.started(folders.config) }, 3000)
        // List or grid, shared with the desktop launcher (achievements_view).
        findViewById<ChipGroup>(R.id.achievements_view).apply {
            // Icons only; the name on a long press (tooltip).
            for (id in listOf(R.id.achievements_view_list, R.id.achievements_view_grid)) {
                findViewById<Chip>(id).apply { TooltipCompat.setTooltipText(this, contentDescription) }
            }
            check(if (config["achievements_view"] == "grid") R.id.achievements_view_grid else R.id.achievements_view_list)
            setOnCheckedStateChangeListener { _, ids ->
                val grid = ids.firstOrNull() == R.id.achievements_view_grid
                if ((config["achievements_view"] == "grid") != grid) {
                    config["achievements_view"] = if (grid) "grid" else "list"
                    config.save()
                }
                refreshAchievements()
            }
        }
        findViewById<Button>(R.id.game_choose).setOnClickListener { choose(pickGame) }
        findViewById<Button>(R.id.game_extract_iso).setOnClickListener {
            if (IsoExtractService.status.state == JobState.RUNNING) {
                IsoExtractService.stop(this)
            } else if (filesReady()) {
                // Some providers don't type .iso files; the service checks the image itself.
                pickIso.launch(arrayOf("application/x-iso9660-image", "application/octet-stream", "*/*"))
            }
        }
        findViewById<Button>(R.id.files_choose).setOnClickListener { choose(pickFiles) }
        findViewById<Button>(R.id.files_scan).setOnClickListener {
            if (filesChosen()) scanFiles(folders.files(config))
        }
        findViewById<Button>(R.id.shaders_import).setOnClickListener {
            if (filesReady()) pickShaders.launch(arrayOf("*/*"))
        }
        findViewById<Button>(R.id.save_import).setOnClickListener { if (filesReady()) pickSave.launch(null) }
        findViewById<Button>(R.id.shaders_build).setOnClickListener {
            if (ShaderBuildService.status.state == JobState.RUNNING) {
                ShaderBuildService.stop(this)
            } else {
                // DLC added since the build: only its shaders are translated.
                buildShaders(fresh = false, update = dlcShadersMissing())
            }
        }
        findViewById<Button>(R.id.shaders_add_missing).setOnClickListener {
            // Keeps the cache; translates only what the game met that it lacks.
            if (ShaderBuildService.status.state != JobState.RUNNING) {
                buildShaders(fresh = false, update = true, requestedOnly = true)
            }
        }
        findViewById<Button>(R.id.dlc_add).setOnClickListener {
            if (DlcInstallService.status.state == JobState.RUNNING) {
                DlcInstallService.stop(this)
            } else if (filesReady()) {
                // The packages have no type; .zip files hold them.
                pickDlc.launch(arrayOf("*/*"))
            }
        }
        findViewById<Button>(R.id.shaders_start_over).setOnClickListener { buildShaders(fresh = true) }
        findViewById<View>(R.id.play).setOnClickListener { play() }
        if (split) {
            findViewById<View>(R.id.debug_play).setOnClickListener { play(debug = true) }
            TooltipCompat.setTooltipText(findViewById(R.id.debug_play), getString(R.string.debug_run))
        }
        // The version under RECOMPILED (About's), as the desktop's.
        findViewById<TextView>(R.id.logo_version).text =
            BuildConfig.GIT_VERSION.ifEmpty { "v" + BuildConfig.VERSION_NAME }
        if (inGame) setUpInGame()
        if (inGame) setOverlay(true)
        findViewById<TextView>(R.id.play_notice).setOnClickListener {
            showPage(Page.GAME, if (filesChosen() && gameFound()) Section.SHADERS else Section.FOLDERS)
        }
    }

    override fun onResume() {
        super.onResume()
        checkDebugRun()
        ShaderBuildService.listener = { status ->
            showShaderBuild(status)
            if (status.state != JobState.RUNNING) {
                refresh()
                playIfBuilt(status)
            }
        }
        DlcInstallService.listener = { status ->
            showDlcInstall(status)
            if (status.state != JobState.RUNNING) {
                if (section == Section.DLC) refreshDlc()
                summaries[Section.DLC]?.text = summary(Section.DLC)
                // Added content brings shaders of its own: add them to the
                // cache now when Game data › DLC asks for it (once per install;
                // the status stays as it ended).
                if (status !== dlcHandled && status.installed > 0) {
                    dlcHandled = status
                    if (config.bool("dlc_shaders", false) && dlcShadersMissing() && ShaderBuildService.status.state != JobState.RUNNING) {
                        buildShaders(fresh = false, update = true)
                    }
                }
                refresh()
            }
        }
        BackupService.listener = { status ->
            showBackup(status)
            if (status.state != JobState.RUNNING && status !== BackupService.handled) {
                BackupService.handled = status
                if (status.restoring) finishRestore(status)
                backupSizes = null
                if (section == Section.BACKUP) refreshBackup()
            }
        }
        // It may have ended while the launcher was in the background.
        BackupService.listener?.invoke(BackupService.status)
        IsoExtractService.listener = { status ->
            showIsoExtract(status)
            if (status.state == JobState.DONE && status.out.isNotEmpty()) {
                // The new folder is the game (once: the status stays DONE).
                if (config["game_data"] != status.out) {
                    config["game_data"] = status.out
                    save()
                }
            }
            if (status.state != JobState.RUNNING) refresh()
        }
        (getSystemService(Context.INPUT_SERVICE) as InputManager).registerInputDeviceListener(inputListener, null)
        // The game may have changed the settings (its in-game menu).
        config = LauncherConfig.load(folders.config)
        val recreating = applyLanguage()
        refresh()
        // The build may have ended while the launcher was in the background.
        playIfBuilt(ShaderBuildService.status)
        // Not while the language change is about to recreate the launcher:
        // the new one asks, once it is up.
        if (!inGame && !recreating) afterAccess()
        val restart = folders.restartRequest
        if (!inGame && restart.isFile) {
            val what = restart.readText().trim()
            restart.delete()
            if (what == "game") startGame()
        } else if (!inGame && !recreating && autoStart) {
            autoStart = false
            if (readyToStart()) startGame()
        }
    }

    /**
     * Start the game directly: Play's checks without its prompts. Anything
     * missing (Files folder, game, access, shaders, a job running, a debug
     * run's summary to show) leaves the launcher up, where Play says what.
     */
    private fun readyToStart(): Boolean {
        if (!filesChosen() || debugPrefs.getBoolean("active", false)) return false
        if (IsoExtractService.status.state == JobState.RUNNING ||
            ShaderBuildService.status.state == JobState.RUNNING) return false
        val game = gameFolder()?.takeIf { gameFound() } ?: return false
        if (!game.absolutePath.startsWith(folders.root.absolutePath) && !StorageAccess.granted(this)) return false
        if (shaderState(folders.shaderCache(config)).first != ShaderState.READY) return false
        if (config["game_data"].isNullOrEmpty()) {
            config["game_data"] = game.absolutePath  // as Play
            config.save()
        }
        return true
    }

    override fun onPause() {
        ShaderBuildService.listener = null
        IsoExtractService.listener = null
        DlcInstallService.listener = null
        BackupService.listener = null
        (getSystemService(Context.INPUT_SERVICE) as InputManager).unregisterInputDeviceListener(inputListener)
        super.onPause()
    }

    /** A new theme picked: the launcher opens again, maybe in the other layout. */
    private var themeChanging = false

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        // Not the views' own state into the other layout: the same ids are
        // other kinds of view there (Play a Button in the drawer layout, a
        // box in the split one), and Android threw restoring one's into the other.
        if (themeChanging) outState.remove("android:viewHierarchyState")
        outState.putString(KEY_PAGE, page.name)
        outState.putString(KEY_SECTION, section?.name)
        outState.putBoolean(KEY_DRAWER, menuOpen())
    }

    // --- Zoom ------------------------------------------------------------------

    /** − 100% + under the logo, as on the desktop; the size resets to 100% on a tap. */
    private fun setUpZoom() {
        val reset = findViewById<TextView>(R.id.zoom_reset)
        TooltipCompat.setTooltipText(reset, getString(R.string.zoom_reset))
        reset.setOnClickListener { setZoom(100) }
        for ((id, step) in listOf(R.id.zoom_out to -10, R.id.zoom_in to 10)) {
            findViewById<View>(id).apply {
                TooltipCompat.setTooltipText(this, contentDescription)
                setOnClickListener { setZoom(shownZoom + step) }
            }
        }
        showZoom()
    }

    private fun showZoom() {
        val reset = findViewById<TextView>(R.id.zoom_reset)
        reset.text = getString(R.string.zoom_percent, shownZoom)
        reset.setTextColor(if (shownZoom != 100) getColor(R.color.accent) else themeColor(this, R.attr.lc_sidebar_text))
        for ((id, step) in listOf(R.id.zoom_out to -10, R.id.zoom_in to 10)) {
            findViewById<View>(id).apply {
                isEnabled = shownZoom + step in ZOOM_MIN..ZOOM_MAX
                alpha = if (isEnabled) 1f else 0.35f
            }
        }
    }

    /**
     * Saves the zoom and scales the launcher to it in place (ZoomFrame), as
     * the desktop's: no new window (opening again showed black a moment).
     * The density takes it at the next start (attachBaseContext), dialogs too.
     */
    private fun setZoom(percent: Int) {
        val zoom = percent.coerceIn(ZOOM_MIN, ZOOM_MAX)
        if (zoom == shownZoom) return
        config["ui_zoom"] = zoom.toString()
        config.save()
        shownZoom = zoom
        zoomFrame.zoom = zoom.toFloat() / uiZoom
        showZoom()
    }

    // --- Language --------------------------------------------------------------

    // The languages on the disc (XLanguage ids, as launcher.cfg's language=)
    // and the launcher's own translations of them; then the fan translations
    // shipped with the app (src/ui/translation.h), named with who made them.
    private val languages = listOf(
        3 to ("Deutsch" to "de"), 1 to ("English" to "en"), 5 to ("Español" to "es"),
        4 to ("Français" to "fr"), 6 to ("Italiano" to "it"),
        *Translation.ALL.map { it.language to (it.name to it.locale) }.toTypedArray(),
        2 to ("日本語" to "ja"),
    )

    /** Sets the app's language to launcher.cfg's (AppCompat recreates the activity when it changes). */
    /** True when it changed the language: the launcher is recreated. */
    private fun applyLanguage(): Boolean {
        val id = config.int("language", 1)
        val tag = languages.firstOrNull { it.first == id }?.second?.second ?: "en"
        if (AppCompatDelegate.getApplicationLocales().toLanguageTags() != tag) {
            AppCompatDelegate.setApplicationLocales(LocaleListCompat.forLanguageTags(tag))
            return true
        }
        return false
    }

    // --- Pages, sections, breadcrumb ------------------------------------------

    private fun setUpPages(savedInstanceState: Bundle?) {
        drawer = findViewById(R.id.drawer)
        // The drawer is the home screen (Play one tap away): it fills the
        // screen. DrawerLayout's MATCH_PARENT keeps a 64dp margin, so the width
        // is set. Again on each rotation.
        drawer?.addOnLayoutChangeListener { d, left, _, right, _, oldLeft, _, oldRight, _ ->
            if (right - left == oldRight - oldLeft) return@addOnLayoutChangeListener
            val width = d.width
            val sidebar = findViewById<View>(R.id.sidebar)
            if (sidebar.layoutParams.width != width) {
                d.post { sidebar.layoutParams = sidebar.layoutParams.apply { this.width = width } }
            }
        }
        findViewById<View>(R.id.menu_button).apply {
            isVisible = drawer != null
            setOnClickListener { drawer?.openDrawer(GravityCompat.START) }
        }
        for (p in Page.entries) findViewById<View>(p.menu).setOnClickListener { showPage(p) }
        // The page's name in a section's breadcrumb goes back to its list.
        findViewById<TextView>(R.id.page_title).setOnClickListener { if (section != null) showPage(page) }
        if (split) {
            // Menu in the breadcrumb: back to the pages.
            findViewById<TextView>(R.id.crumb_menu).apply {
                isFocusable = true
                setOnClickListener { showMenu() }
            }
            for (p in Page.entries) findViewById<MenuButton>(p.menu).apply { textSize = 20f; plain = !launcherTheme.parchment }
        }
        // Back: closes the drawer, then leaves a section for its list.
        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                val d = drawer
                when {
                    padTestShown -> showPadTest(false)
                    d != null && d.isDrawerOpen(GravityCompat.START) -> d.closeDrawer(GravityCompat.START)
                    // Listening for a control (its dialog): Back stops it, staying on the page.
                    ::setup.isInitialized && setup.isListening -> setup.pause()
                    ::remap.isInitialized && remap.isListening -> remap.stop()
                    section != null -> showPage(page)
                    // Split: a page's list goes back to the menu.
                    split && !menuShown -> showMenu()
                    inGame && !overlay -> setOverlay(true)
                    inGame -> resume()
                    // Leaving the launcher takes a second Back within 2 s.
                    android.os.SystemClock.uptimeMillis() - lastBack > 2000 -> {
                        lastBack = android.os.SystemClock.uptimeMillis()
                        toast(getString(R.string.press_back_again))
                    }
                    // Closes it. Android 12+ only moves a task's root to the
                    // back on Back, so the next open found the same launcher
                    // (no Start the game directly, the old page).
                    else -> finish()
                }
            }
        })
        // Saved state, else the intent's extras.
        val state = savedInstanceState ?: intent.extras
        val p = Page.entries.firstOrNull { it.name == state?.getString(KEY_PAGE) } ?: Page.GAME
        val s = Section.entries.firstOrNull { it.name == state?.getString(KEY_SECTION) }
        showPage(p, s)
        // The drawer: open at the launcher's start (Play first; a page picked
        // from it closes it) when Settings › System says so. Over the game it
        // waits for the menu button. Reopened (a theme, a zoom): as it was.
        val open = state?.takeIf { it.containsKey(KEY_DRAWER) }?.getBoolean(KEY_DRAWER)
            ?: (!inGame && !split && menuAtStart())
        if (open) {
            if (split) showMenu() else drawer?.openDrawer(GravityCompat.START, false)
        }
    }

    /** Settings › System › Open the menu at start (the drawer layout's); on by default. */
    private fun menuAtStart() = config["menu_at_start"] != "0"

    /** The menu is up: the drawer open, or (split) the pages on the right. */
    private fun menuOpen() = if (split) menuShown else drawer?.isDrawerOpen(GravityCompat.START) == true

    /** Split: the menu on the right, the breadcrumb only "Menu"; the page shown stays lit in it. */
    private fun showMenu() {
        if (!split) return
        showPadTest(false)
        setup.pause()
        remap.stop()
        menuShown = true
        findViewById<View>(R.id.menu_scroll).isVisible = true
        findViewById<View>(R.id.page_frame).isVisible = false
        for (id in listOf(R.id.crumb_menu_sep, R.id.page_title, R.id.crumb_sep, R.id.section_title)) {
            findViewById<View>(id).isVisible = false
        }
        findViewById<TextView>(R.id.crumb_menu).apply {
            isClickable = false
            setTextColor(themeColor(this@LauncherActivity, R.attr.lc_sidebar_text))
        }
        findViewById<View>(R.id.menu_scroll).scrollTo(0, 0)
    }

    /** Shows a page: its section `s`, else its list (or its own view). */
    private fun showPage(p: Page, s: Section? = null) {
        showPadTest(false)
        if (inGame) setOverlay(false)
        // Listening for a control stops with its section.
        setup.pause()
        remap.stop()
        page = p
        section = s?.takeIf { it in p.sections && it.enabled && (it != Section.GPU || GpuDrivers.supported) }
        for (other in Page.entries) findViewById<MenuButton>(other.menu).current = other == p
        val shown = section?.view ?: p.view.takeIf { it != 0 } ?: R.id.section_list
        val pages = findViewById<ViewGroup>(R.id.section_list).parent as ViewGroup
        for (i in 0 until pages.childCount) pages.getChildAt(i).isVisible = pages.getChildAt(i).id == shown
        if (shown == R.id.section_list) showList()
        // The title: "Game data", or "Game data › Shader cache".
        val title = findViewById<TextView>(R.id.page_title)
        title.setText(p.title)
        title.isClickable = section != null
        // Split: boxes on the dark side (the last one bright); else on the parchment.
        val (bright, dim) = if (split) R.attr.lc_sidebar_text to R.attr.lc_sidebar_text_dim
            else R.attr.lc_panel_text to R.attr.lc_panel_text_dim
        if (split) {
            menuShown = false
            title.isFocusable = section != null
            findViewById<View>(R.id.menu_scroll).isVisible = false
            findViewById<View>(R.id.page_frame).isVisible = true
            findViewById<View>(R.id.crumb_menu_sep).isVisible = true
            title.isVisible = true
            findViewById<TextView>(R.id.crumb_menu).apply {
                isClickable = true
                setTextColor(themeColor(this@LauncherActivity, dim))
            }
        } else {
            title.background = if (section != null) selectable() else null
        }
        title.setTextColor(themeColor(this, if (section != null) dim else bright))
        findViewById<View>(R.id.crumb_sep).isVisible = section != null
        findViewById<TextView>(R.id.section_title).apply {
            isVisible = section != null
            section?.let { setText(it.title) }
        }
        findViewById<View>(R.id.crumb_scroll).scrollTo(0, 0)
        findViewById<NestedScrollView>(R.id.panel_scroll).scrollTo(0, 0)
        drawer?.closeDrawer(GravityCompat.START)
        section?.refresh(this) ?: run { if (p == Page.ACHIEVEMENTS) refreshAchievements() }
    }

    private fun selectable() = TypedValue().let {
        theme.resolveAttribute(android.R.attr.selectableItemBackground, it, true)
        ContextCompat.getDrawable(this, it.resourceId)
    }

    /** The page's sections as rows: the name, a line of its state, a chevron. */
    private fun showList() {
        val list = findViewById<LinearLayout>(R.id.section_list)
        list.removeAllViews()
        summaries.clear()
        for (s in page.sections.filter { it != Section.GPU || GpuDrivers.supported }) {
            list.addView(row(getString(s.title), summary(s), s.enabled, { summaries[s] = it }) { showPage(page, s) })
        }
        LauncherArt.applyFonts(list)
    }

    private fun row(title: String, summary: String?, enabled: Boolean = true, summaryView: ((TextView) -> Unit)? = null,
                    share: (() -> Unit)? = null, onClick: (() -> Unit)?): View {
        val dp = resources.displayMetrics.density
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = (56 * dp).toInt()
            setPadding((14 * dp).toInt(), (10 * dp).toInt(), (10 * dp).toInt(), (10 * dp).toInt())
            background = ContextCompat.getDrawable(context, R.drawable.row_background)
            isEnabled = enabled
            alpha = if (enabled) 1f else 0.5f
            if (enabled && onClick != null) setOnClickListener { onClick() }
        }
        val texts = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        texts.addView(TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_RowTitle)
            text = title
        })
        if (!summary.isNullOrEmpty()) {
            texts.addView(TextView(this).apply {
                setTextAppearance(R.style.Text_Paper_Hint)
                text = summary
                summaryView?.invoke(this)
            })
        }
        row.addView(texts, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        if (share != null) {
            row.addView(ImageButton(this).apply {
                setImageResource(R.drawable.ic_share)
                contentDescription = getString(R.string.log_share)
                background = ContextCompat.getDrawable(context, R.drawable.row_background)
                setOnClickListener { share() }
            }, LinearLayout.LayoutParams((48 * dp).toInt(), (48 * dp).toInt()))
        }
        if (onClick != null) {
            row.addView(TextView(this).apply {
                text = "›"
                textSize = 26f
                setTextColor(themeColor(context, R.attr.lc_panel_text_dim))
                setPadding((8 * dp).toInt(), 0, 0, 0)
            })
        }
        return row
    }

    private fun hint(text: String) = TextView(this).apply {
        setTextAppearance(R.style.Text_Paper_Hint)
        this.text = text
        setPadding(0, (8 * resources.displayMetrics.density).toInt(), 0, 0)
    }

    /** A section's line in the list. */
    private fun summary(s: Section): String? = s.summary(this)

    private fun percent(fraction: Double) = (fraction * 100 + 0.5).toInt()

    // --- Advanced: environment variables -----------------------------------------
    // launcher.cfg env.NAME=value lines; the game sets them when it starts
    // (src/ui/launcher.cpp ApplyEnvironment), as the desktop's Settings › Advanced.

    private val envName = Regex("[A-Za-z_][A-Za-z0-9_]*")

    private fun setupEnv() {
        val rows = findViewById<LinearLayout>(R.id.env_rows)
        val text = findViewById<TextView>(R.id.env_text)
        val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        findViewById<Button>(R.id.env_add).setOnClickListener {
            val row = envRow(rows, "", "")
            rows.addView(row)
            row.findViewById<View>(R.id.env_name).requestFocus()
        }
        findViewById<Button>(R.id.env_paste).setOnClickListener {
            clipboard.primaryClip?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.coerceToText(this)?.let {
                text.text = it.toString()
            }
        }
        findViewById<Button>(R.id.env_apply_text).setOnClickListener {
            val read = parseEnv(text.text.toString())
            if (read.isEmpty()) {
                toast(getString(R.string.env_none_found))
                return@setOnClickListener
            }
            writeEnv(config.withPrefix(ENV_PREFIX).toMap() + read)
            text.text = ""
            refreshEnv()
            toast(resources.getQuantityString(R.plurals.env_added, read.size, read.size))
        }
        findViewById<Button>(R.id.env_copy).setOnClickListener {
            val lines = config.withPrefix(ENV_PREFIX).joinToString("") { (n, v) -> "$n=$v\n" }
            clipboard.setPrimaryClip(ClipData.newPlainText(getString(R.string.env_title), lines))
            toast(getString(R.string.env_copied))
        }
        findViewById<Button>(R.id.env_clear).setOnClickListener {
            writeEnv(emptyMap())
            refreshEnv()
        }
    }

    /** The rows: launcher.cfg's variables (rows being typed are dropped). */
    private fun refreshEnv() {
        val rows = findViewById<LinearLayout>(R.id.env_rows)
        rows.removeAllViews()
        for ((name, value) in config.withPrefix(ENV_PREFIX)) rows.addView(envRow(rows, name, value))
    }

    private fun envRow(parent: ViewGroup, name: String, value: String): View {
        val row = LayoutInflater.from(this).inflate(R.layout.env_row, parent, false)
        val box = row.findViewById<TextInputLayout>(R.id.env_name_box)
        val nameField = row.findViewById<TextInputEditText>(R.id.env_name)
        val valueField = row.findViewById<TextInputEditText>(R.id.env_value)
        nameField.setText(name)
        valueField.setText(value)
        val changed = { _: android.text.Editable? ->
            val n = nameField.text.toString().trim()
            box.error = if (n.isNotEmpty() && !envName.matches(n)) getString(R.string.env_invalid) else null
            storeEnv()
        }
        nameField.doAfterTextChanged(changed)
        valueField.doAfterTextChanged(changed)
        row.findViewById<Button>(R.id.env_remove).setOnClickListener {
            parent.removeView(row)
            storeEnv()
        }
        return row
    }

    /** The rows into launcher.cfg: valid names only, the first of a name wins. */
    private fun storeEnv() {
        val rows = findViewById<LinearLayout>(R.id.env_rows)
        val env = LinkedHashMap<String, String>()
        for (i in 0 until rows.childCount) {
            val row = rows.getChildAt(i)
            val n = row.findViewById<TextView>(R.id.env_name).text.toString().trim()
            if (envName.matches(n) && n !in env) env[n] = row.findViewById<TextView>(R.id.env_value).text.toString()
        }
        writeEnv(env)
    }

    private fun writeEnv(env: Map<String, String>) {
        if (env == config.withPrefix(ENV_PREFIX).toMap()) return
        config.removePrefix(ENV_PREFIX)
        for ((n, v) in env) config[ENV_PREFIX + n] = v
        config.save()
    }

    /** NAME=value lines: an env.txt, shell export lines, launcher.cfg env. lines; # comments. */
    private fun parseEnv(text: String): Map<String, String> {
        val env = LinkedHashMap<String, String>()
        for (raw in text.lines()) {
            var line = raw.trim()
            if (line.isEmpty() || line.startsWith("#")) continue
            line = line.removePrefix("export ").removePrefix(ENV_PREFIX)
            val eq = line.indexOf('=')
            if (eq <= 0) continue
            val n = line.substring(0, eq).trim()
            var v = line.substring(eq + 1).trim()
            if (v.length >= 2 && (v[0] == '"' || v[0] == '\'') && v.last() == v[0]) v = v.substring(1, v.length - 1)
            if (envName.matches(n)) env[n] = v
        }
        return env
    }

    // --- Folders ---------------------------------------------------------------

    /** The game folder: launcher.cfg's, else extracted/ when the game is there. */
    private fun gameFolder(): File? =
        config["game_data"]?.takeIf { it.isNotEmpty() }?.let(::File)
            ?: folders.defaultGame.takeIf { File(it, "default.xex").isFile }

    private fun gameFound() = gameFolder()?.let { File(it, "default.xex").isFile } == true

    /**
     * A Files folder of the player's own: not the default, inside the app's
     * folder (Android/data/…), which Android deletes with the app, saves and
     * all, and which other apps and the computer can't always reach.
     */
    private fun filesChosen(): Boolean {
        val chosen = config["data_folder"]?.takeIf { it.isNotEmpty() } ?: return false
        return !insideAppFolder(File(chosen))
    }

    private fun insideAppFolder(f: File): Boolean {
        val path = f.absolutePath + "/"
        return path.startsWith(folders.root.absolutePath + "/") || path.startsWith(filesDir.absolutePath + "/")
    }

    /** True with a Files folder chosen; else asks for one (Play, the disc image, add-ons and the rest wait for it). */
    private fun filesReady(): Boolean {
        if (filesChosen()) return true
        askForFiles()
        return false
    }

    private var filesDialog: androidx.appcompat.app.AlertDialog? = null

    /**
     * Back from the system's "All files access" page (or at start): what
     * waited for it goes on (the Files folder's question, a folder picker);
     * else, with no Files folder yet, the start asks for one.
     */
    private fun afterAccess() {
        val pending = pendingPick
        if (pending != null) {
            pendingPick = null
            if (pending == PICK_ASK_FILES) {
                if (!filesChosen()) askForFiles()  // asks for the access again when still missing
            } else if (StorageAccess.granted(this)) {
                pickers().getOrNull(pending)?.launch(null)
            }
            return
        }
        if (!askedForFiles && !filesChosen()) askForFiles()
    }

    private fun pickers() = listOf(pickFiles, pickGame)

    // Access first (the folder can't be used without it), then the Files
    // folder's question. Counts as asked only once answered: applying the
    // language at start recreates the activity, which closes a dialog shown
    // before that.
    private fun askForFiles() {
        if (filesDialog?.isShowing == true) return
        if (!StorageAccess.granted(this)) {
            filesDialog = dialog()
                .setTitle(R.string.access_title)
                .setMessage(R.string.access_text)
                .setPositiveButton(R.string.open_settings) { _, _ ->
                    pendingPick = PICK_ASK_FILES
                    StorageAccess.request(this)
                }
                .setNegativeButton(R.string.cancel) { _, _ -> askedForFiles = true }
                .setOnCancelListener { askedForFiles = true }
                .show()
            return
        }
        filesDialog = dialog()
            .setTitle(R.string.files_choose_title)
            .setMessage(R.string.files_choose_text)
            .setPositiveButton(R.string.choose_folder) { _, _ -> askedForFiles = true; choose(pickFiles) }
            .setNegativeButton(R.string.cancel) { _, _ -> askedForFiles = true }
            .setOnCancelListener { askedForFiles = true }
            .show()
    }

    override fun onDestroy() {
        // Closed, not crashed (but not a recreate, which is a start of its own).
        if (isFinishing) ImportGuard.started(folders.config)
        // Closed with the activity (not answered): asked again by the next one.
        filesDialog?.dismiss()
        filesDialog = null
        super.onDestroy()
    }

    private fun choose(picker: androidx.activity.result.ActivityResultLauncher<Uri?>) {
        if (!StorageAccess.granted(this)) {
            dialog()
                .setTitle(R.string.access_title)
                .setMessage(R.string.access_text)
                .setPositiveButton(R.string.open_settings) { _, _ ->
                    // Picked once access is given (afterAccess).
                    pendingPick = pickers().indexOf(picker).takeIf { it >= 0 }
                    StorageAccess.request(this)
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
            return
        }
        picker.launch(null)
    }

    private fun folderPicked(uri: Uri, files: Boolean) {
        val path = StorageAccess.treePath(uri)
        if (path == null) {
            toast(getString(R.string.folder_unsupported))
            return
        }
        if (files) {
            if (insideAppFolder(path)) {
                toast(getString(R.string.files_in_app_folder))
                return
            }
            if (!path.isDirectory && !path.mkdirs() || !path.canWrite()) {
                toast(getString(R.string.files_not_writable))
                return
            }
            val old = folders.files(config)
            if (old.absoluteFile == path.absoluteFile) return
            config["data_folder"] = path.absolutePath
            save()
            // Looking in and beside it is the player's choice (files_scan): the
            // Folders section shows that button, so that's where the player goes.
            offerMove(old, path) {
                refreshFiles()
                if (!inGame) {
                    if (page != Page.GAME || section != Section.FOLDERS) showPage(Page.GAME, Section.FOLDERS)
                    findViewById<Button>(R.id.files_scan)?.let { scan ->
                        scan.post { scan.requestFocus(); scan.parent.requestChildFocus(scan, scan) }
                    }
                }
            }
            return
        } else {
            config["game_data"] = path.absolutePath
        }
        save()
    }

    // --- Moving the Files folder ------------------------------------------------

    /** After choosing another Files folder: what the old one holds can come along. */
    private fun offerMove(old: File, new: File, then: () -> Unit) {
        val entries = old.listFiles()?.filter { it.name != ".nomedia" }.orEmpty()
        if (entries.isEmpty()) return then()
        if (busyWithFiles()) {
            toast(getString(R.string.files_move_later))
            return then()
        }
        var answered = false
        dialog()
            .setTitle(R.string.files_move_title)
            .setMessage(getString(R.string.files_move_text, old.absolutePath))
            .setPositiveButton(R.string.files_move) { _, _ -> answered = true; moveFiles(old, new, then) }
            .setNegativeButton(R.string.files_move_leave) { _, _ -> answered = true; then() }
            .setOnDismissListener { if (!answered) then() }
            .show()
    }

    /**
     * The Files folder (Scan nearby folders button): what the player keeps in it or below
     * (FilesScan, as the desktop's first start beside the launcher). The
     * game folder when none is set, a save when the folder has none of its
     * own (added as a slot, in use), add-ons not added yet; an older Files
     * folder's saves, installed add-ons and caches (OldFiles), on the player's yes.
     */
    private fun scanFiles(dir: File) {
        if (inGame) return
        // While it looks: a dialog (Cancel drops what was found), the folder buttons off.
        val folderButtons = listOf(R.id.files_choose, R.id.files_scan, R.id.game_choose).map { findViewById<Button>(it) }
        folderButtons.forEach { it.isEnabled = false }
        // Beside it too, unless the folder is at the top of a storage volume.
        val beside = FilesScan.looksBeside(dir)
        val where = if (beside) dir.absoluteFile.parent ?: dir.absolutePath else dir.absolutePath
        var lookingAt: TextView? = null  // the folder being searched from
        val cancelled = java.util.concurrent.atomic.AtomicBoolean(false)
        val builder = dialog()
        val shown = builder
            .setTitle(R.string.files_scanning)
            .setView(LinearLayout(builder.context).apply {
                orientation = LinearLayout.VERTICAL
                val pad = (24 * resources.displayMetrics.density).toInt()
                setPadding(pad, pad / 2, pad, 0)
                addView(com.google.android.material.progressindicator.LinearProgressIndicator(context).apply {
                    isIndeterminate = true
                })
                // In the dialog's colours (hint() is for the paper pages).
                addView(hint(dir.absolutePath).apply {
                    lookingAt = this
                    setTextColor(com.google.android.material.color.MaterialColors.getColor(
                        builder.context, com.google.android.material.R.attr.colorOnSurfaceVariant, currentTextColor))
                })
            })
            .setNegativeButton(R.string.cancel) { _, _ ->
                cancelled.set(true)
                folderButtons.forEach { it.isEnabled = true }
            }
            .setCancelable(false)
            .show()
        val haveGame = gameFound()
        Thread {
            val found = FilesScan.scan(dir, haveGame, cancelled = { cancelled.get() }) { from ->
                runOnUiThread { lookingAt?.text = from.absolutePath }
            }
            if (cancelled.get()) return@Thread  // the dialog is gone and the buttons back on
            val plan = found.oldFiles?.let { old ->
                runCatching { OldFiles.plan(old, dir) { shaderState(it).first == ShaderState.READY } }.getOrNull()
            }?.takeIf { !it.empty }
            val dlc = newDlc(found.dlc, dir)
            runOnUiThread {
                if (cancelled.get()) return@runOnUiThread
                shown.dismiss()
                folderButtons.forEach { it.isEnabled = true }
                if (isFinishing || isDestroyed || folders.files(config).absoluteFile != dir.absoluteFile) return@runOnUiThread
                found.game?.let { game ->
                    if (!gameFound()) {
                        config["game_data"] = game.absolutePath
                        save()
                        toast(getString(R.string.files_found_game, game.absolutePath))
                    }
                }
                when {
                    plan != null -> askOldFiles(plan, dir) { Thread { addDlcFound(newDlc(found.dlc, dir)) }.start() }
                    dlc.isNotEmpty() -> addDlc(dlc)
                    found.game == null -> toast(if (beside) getString(R.string.files_scan_nothing, where)
                                                else getString(R.string.files_scan_nothing_inside, where))
                }
            }
        }.start()
    }

    /** Add-on packages and zips found, not added yet. Not on the UI thread (they're read). */
    private fun newDlc(found: List<File>, files: File): List<Uri> =
        found.map { Uri.fromFile(it) }.filter { Dlc.alreadyAdded(files, dlcCandidates(it)).isEmpty() }

    private fun addDlcFound(dlc: List<Uri>) = runOnUiThread {
        if (!isFinishing && !isDestroyed && dlc.isNotEmpty()) addDlc(dlc)
    }

    /**
     * An older Files folder found by the scan (OldFiles): says what it has
     * that this one doesn't and copies it on Copy. [then] either way.
     */
    private fun askOldFiles(plan: OldFiles.Plan, files: File, then: () -> Unit) {
        val lines = ArrayList<String>()
        if (plan.saves.isNotEmpty()) lines += getString(R.string.files_old_saves, plan.saves.size)
        if (plan.dlc.isNotEmpty()) lines += getString(R.string.files_old_dlc, plan.dlc.joinToString(", ") { it.name })
        if (plan.shaders != null) lines += getString(R.string.files_old_shaders)
        if (plan.caches.isNotEmpty()) lines += getString(R.string.files_old_caches)
        var answered = false
        dialog()
            .setTitle(R.string.files_old_title)
            .setMessage(getString(R.string.files_old_text, plan.from.absolutePath, lines.joinToString("\n"),
                Formatter.formatShortFileSize(this, plan.bytes)))
            .setPositiveButton(R.string.files_old_copy) { _, _ -> answered = true; copyOldFiles(plan, files, then) }
            .setNegativeButton(R.string.files_old_skip) { _, _ -> answered = true; then() }
            .setOnDismissListener { if (!answered) then() }
            .show()
    }

    private fun copyOldFiles(plan: OldFiles.Plan, files: File, then: () -> Unit) {
        if (busyWithFiles()) {
            toast(getString(R.string.files_old_later))
            then()
            return
        }
        val stop = java.util.concurrent.atomic.AtomicBoolean(false)
        val bar = com.google.android.material.progressindicator.LinearProgressIndicator(this).apply {
            max = 1000
            val pad = (24 * resources.displayMetrics.density).toInt()
            setPadding(pad, pad / 2, pad, 0)
        }
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; addView(bar) }
        val shown = dialog()
            .setTitle(R.string.files_old_copying)
            .setView(box)
            .setNegativeButton(R.string.cancel) { _, _ -> stop.set(true) }
            .setCancelable(false)
            .show()
        Thread {
            var last = 0L
            val result = OldFiles.copy(plan, files, object : OldFiles.Progress {
                override val cancelled get() = stop.get()
                override fun done(bytes: Long, total: Long) {
                    val now = System.currentTimeMillis()
                    if (now - last < 250) return
                    last = now
                    val at = (bytes * 1000 / total).toInt().coerceIn(0, 1000)
                    runOnUiThread { bar.setProgressCompat(at, true) }
                }
            })
            runOnUiThread {
                if (shown.isShowing) shown.dismiss()
                if (isFinishing || isDestroyed) return@runOnUiThread
                val copied = ArrayList<String>()
                if (result.saves > 0) copied += getString(R.string.files_old_saves, result.saves)
                if (result.dlc > 0) copied += getString(R.string.files_old_dlc, result.dlc.toString())
                if (result.shaders) copied += getString(R.string.files_old_shaders)
                if (result.caches > 0) copied += getString(R.string.files_old_caches)
                val text = if (result.errors.isEmpty()) getString(R.string.files_old_done)
                           else getString(R.string.files_old_failed, result.errors.joinToString("; "))
                dialog()
                    .setTitle(R.string.files_old_title_done)
                    .setMessage(if (copied.isEmpty()) text else text + "\n\n" + copied.joinToString("\n"))
                    .setPositiveButton(android.R.string.ok, null)
                    .setOnDismissListener { then() }
                    .show()
                refresh()
                refreshSaves()
                refreshDlc()
            }
        }.start()
    }

    private fun busyWithFiles() = inGame ||
        ShaderBuildService.status.state == JobState.RUNNING ||
        IsoExtractService.status.state == JobState.RUNNING ||
        DlcInstallService.status.state == JobState.RUNNING ||
        BackupService.status.state == JobState.RUNNING

    private fun moveFiles(old: File, new: File, then: () -> Unit) {
        val bar = com.google.android.material.progressindicator.LinearProgressIndicator(this).apply {
            max = 1000
            val pad = (24 * resources.displayMetrics.density).toInt()
            setPadding(pad, pad / 2, pad, 0)
        }
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; addView(bar) }
        val shown = dialog()
            .setTitle(R.string.files_moving)
            .setView(box)
            .setCancelable(false)
            .show()
        Thread {
            val total = old.walkTopDown().filter { it.isFile }.sumOf { it.length() }.coerceAtLeast(1L)
            var done = 0L
            var last = 0L
            var failed: String? = null
            fun step(bytes: Long) {
                done += bytes
                val now = System.currentTimeMillis()
                if (now - last < 250) return
                last = now
                val at = (done * 1000 / total).toInt()
                runOnUiThread { bar.setProgressCompat(at, true) }
            }
            // A folder or file is renamed when it can be (same storage), else copied and deleted.
            fun move(src: File, dst: File) {
                if (src.isDirectory) {
                    if (!dst.exists() && src.renameTo(dst)) {
                        step(dst.walkTopDown().filter { it.isFile }.sumOf { it.length() })
                        return
                    }
                    dst.mkdirs()
                    src.listFiles()?.forEach { move(it, File(dst, it.name)) }
                    src.delete()
                } else {
                    val size = src.length()
                    if (!(dst.delete() || !dst.exists()) || !src.renameTo(dst)) {
                        val part = File(dst.parentFile, dst.name + ".part")
                        src.inputStream().use { input -> part.outputStream().use { input.copyTo(it) } }
                        if (!part.renameTo(dst)) throw java.io.IOException("rename failed: $dst")
                        src.delete()
                    }
                    step(size)
                }
            }
            try {
                old.listFiles()?.filter { it.name != ".nomedia" }?.forEach { move(it, File(new, it.name)) }
            } catch (e: Exception) {
                failed = e.message ?: e.toString()
            }
            runOnUiThread {
                shown.dismiss()
                // A game extracted into the old folder (the disc image) moved with it.
                val game = config["game_data"].orEmpty()
                val prefix = old.absolutePath + "/"
                if (game.startsWith(prefix)) {
                    val moved = File(new, game.removePrefix(prefix))
                    if (File(moved, "default.xex").isFile) config["game_data"] = moved.absolutePath
                }
                save()
                toast(failed?.let { getString(R.string.files_move_failed, it) } ?: getString(R.string.files_moved))
                then()
            }
        }.start()
    }

    // --- Shader cache ----------------------------------------------------------

    private enum class ShaderState { READY, MISSING, OUTDATED, UNKNOWN }

    /** As ShaderCacheFitFor (src/ui/launcher.cpp), from the file's header. */
    private fun shaderState(file: File): Pair<ShaderState, Int> {
        val version = if (file.isFile) file.inputStream().use(::cacheVersion) ?: -1 else 0
        if (version == 0) return ShaderState.MISSING to 0
        if (version < BuildConfig.SHADER_CACHE_MIN_VERSION || version > BuildConfig.SHADER_CACHE_VERSION) {
            return ShaderState.UNKNOWN to version
        }
        // As launcher.cpp ShaderCacheFitFor: a render resolution other than the
        // game's needs format 8 (scaled resolves), unequal width and height 12.
        val (renderW, renderH) = renderPixels()
        val needed = when {
            renderW * 720 != renderH * 1280 -> 12
            renderW != 1280 || renderH != 720 -> 8
            else -> BuildConfig.SHADER_CACHE_MIN_VERSION
        }
        return (if (version < needed) ShaderState.OUTDATED else ShaderState.READY) to version
    }

    private fun shaderText(state: Pair<ShaderState, Int>): String = when (state.first) {
        ShaderState.READY -> getString(R.string.shaders_ready, Formatter.formatShortFileSize(this, folders.shaderCache(config).length()))
        ShaderState.MISSING -> getString(R.string.shaders_missing)
        ShaderState.OUTDATED -> getString(R.string.shaders_outdated, state.second)
        ShaderState.UNKNOWN -> getString(R.string.shaders_unknown, state.second)
    }

    /** The version in a cache's header ("MSHC", then a little-endian uint32), or null. */
    private fun cacheVersion(input: InputStream): Int? {
        val header = ByteArray(8)
        if (DataInputStream(input).runCatching { readFully(header) }.isFailure) return null
        if (String(header, 0, 4, Charsets.US_ASCII) != "MSHC") return null
        return (header[4].toInt() and 0xff) or ((header[5].toInt() and 0xff) shl 8) or
            ((header[6].toInt() and 0xff) shl 16) or ((header[7].toInt() and 0xff) shl 24)
    }

    private fun importShaders(uri: Uri) {
        val target = folders.shaderCache(config)
        val version = contentResolver.openInputStream(uri)?.use(::cacheVersion)
        if (version == null || version < BuildConfig.SHADER_CACHE_MIN_VERSION ||
            version > BuildConfig.SHADER_CACHE_VERSION
        ) {
            toast(getString(R.string.shaders_import_failed, uri.lastPathSegment ?: ""))
            return
        }
        try {
            target.parentFile?.mkdirs()
            val temp = File(target.parentFile, target.name + ".import")
            contentResolver.openInputStream(uri)?.use { input ->
                temp.outputStream().use { input.copyTo(it) }
            }
            if (!temp.renameTo(target)) throw IllegalStateException("rename failed")
            toast(getString(R.string.shaders_imported))
        } catch (e: Exception) {
            toast(getString(R.string.shaders_import_failed, e.message ?: ""))
        }
        refresh()
    }

    /** Starts the build (a stopped one continues unless `fresh`; `update`: only shaders not in the cache). */
    private fun buildShaders(fresh: Boolean, update: Boolean = false, requestedOnly: Boolean = false) {
        if (!filesReady()) return
        if (IsoExtractService.status.state == JobState.RUNNING) {
            toast(IsoExtractService.statusText(this, IsoExtractService.status))
            return
        }
        val game = gameFolder()
        if (game == null || !gameFound()) {
            toast(getString(R.string.game_needed))
            return
        }
        if (!game.absolutePath.startsWith(folders.root.absolutePath) && !StorageAccess.granted(this)) {
            choose(pickGame)
            return
        }
        // The progress notification (asked once; the build runs without it too).
        if (Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }
        ShaderBuildService.start(this, game, folders.shaderCache(config), fresh, update, requestedOnly)
    }

    // --- Disc image ----------------------------------------------------------------

    /**
     * Extracts the picked .iso into the Files folder, in a folder named after
     * the image (as the desktop launcher does), with IsoExtractService.
     */
    private fun extractIso(uri: Uri) {
        if (ShaderBuildService.status.state == JobState.RUNNING) {
            toast(getString(R.string.shaders_building))
            return
        }
        if (Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }
        val name = runCatching {
            contentResolver.query(uri, arrayOf(android.provider.OpenableColumns.DISPLAY_NAME), null, null, null)
                ?.use { if (it.moveToFirst()) it.getString(0) else null }
        }.getOrNull()?.substringBeforeLast('.')?.replace('/', '_')?.trim()?.takeIf { it.isNotEmpty() } ?: "game"
        IsoExtractService.start(this, uri, File(folders.files(config), name), File(folders.files(config), "cache"))
        showIsoExtract(IsoExtractService.status)
    }

    private fun showIsoExtract(s: IsoExtractService.Status) {
        val running = s.state == JobState.RUNNING
        val progress = findViewById<LinearProgressIndicator>(R.id.iso_progress)
        progress.isVisible = running
        if (running && s.totalBytes > 0) {
            progress.isIndeterminate = false
            progress.max = 1000
            progress.progress = (s.doneBytes * 1000 / s.totalBytes).toInt()
        }
        val text = IsoExtractService.statusText(this, s)
        findViewById<TextView>(R.id.iso_status).apply {
            isVisible = text.isNotEmpty()
            this.text = text
        }
        findViewById<Button>(R.id.game_extract_iso).apply {
            setText(if (running) R.string.iso_stop else R.string.iso_extract)
            // The game reads the folder.
            isEnabled = !inGame
        }
        findViewById<Button>(R.id.game_choose).isEnabled = !running
    }

    /** The build's progress line and buttons (as the desktop launcher's). */
    private fun showShaderBuild(s: ShaderBuildService.Status) {
        val running = s.state == JobState.RUNNING
        val progress = findViewById<LinearProgressIndicator>(R.id.shaders_progress)
        progress.isVisible = running
        when {
            s.total > 0 -> { progress.isIndeterminate = false; progress.max = s.total; progress.progress = s.done }
            s.packages > 0 -> { progress.isIndeterminate = false; progress.max = s.packages; progress.progress = s.read }
            else -> if (!progress.isIndeterminate) {
                progress.isVisible = false
                progress.isIndeterminate = true
                progress.isVisible = running
            }
        }
        val text = ShaderBuildService.statusText(this, s)
        findViewById<TextView>(R.id.shaders_build_status).apply {
            isVisible = text.isNotEmpty()
            this.text = text
        }
        val cache = folders.shaderCache(config)
        val stoppedAt = if (running) 0 else ShaderBuildService.stoppedAt(cache)
        val dlcMissing = !running && dlcShadersMissing()
        if (dlcMissing && text.isEmpty()) {
            findViewById<TextView>(R.id.shaders_build_status).apply {
                isVisible = true
                setText(R.string.dlc_shaders_missing)
            }
        }
        val seenMissing = if (running || dlcMissing || inGame) 0 else shadersSeenMissing()
        if (seenMissing > 0 && text.isEmpty()) {
            findViewById<TextView>(R.id.shaders_build_status).apply {
                isVisible = true
                this.text = resources.getQuantityString(R.plurals.shaders_seen_missing, seenMissing, seenMissing)
            }
        }
        findViewById<Button>(R.id.shaders_add_missing).isVisible = seenMissing > 0
        findViewById<Button>(R.id.shaders_build).text = when {
            running -> getString(R.string.shaders_build_stop)
            dlcMissing -> getString(R.string.dlc_shaders_add)
            stoppedAt > 0 -> getString(R.string.shaders_build_continue, stoppedAt)
            shaderState(cache).first == ShaderState.MISSING -> getString(R.string.shaders_build)
            else -> getString(R.string.shaders_rebuild)
        }
        // "Rebuild" starts over by itself; a stopped build can be dropped.
        findViewById<Button>(R.id.shaders_start_over).isVisible = stoppedAt > 0
        findViewById<Button>(R.id.shaders_import).isEnabled = !running && !inGame
        if (inGame) {
            // The game reads the cache; no build or import under it.
            findViewById<Button>(R.id.shaders_build).isEnabled = false
            findViewById<Button>(R.id.shaders_start_over).isEnabled = false
            findViewById<TextView>(R.id.shaders_build_status).apply {
                isVisible = true
                setText(R.string.shaders_in_game)
            }
        }
        summaries[Section.SHADERS]?.text = summary(Section.SHADERS)
    }

    // --- Downloadable content -------------------------------------------------------

    private var dlcHandled: DlcInstallService.Status? = null
    private var dlcConfirm: String? = null  // the package a Remove was tapped for (tap again)

    /**
     * Shaders the game met while playing that the cache lacks: what it wrote to
     * <cache>/shader_dumps since the cache was written (a cache of the current
     * format: --update keeps it). Those draws are skipped (black) until added.
     */
    private fun shadersSeenMissing(): Int {
        val cache = folders.shaderCache(config)
        if (shaderState(cache).second != BuildConfig.SHADER_CACHE_VERSION) return 0
        val built = cache.lastModified()
        return File(cache.parentFile, "shader_dumps").listFiles()
            ?.count { it.name.endsWith(".mc") && it.lastModified() > built } ?: 0
    }

    /** DLC added after the cache was built (a cache of the current format: --update keeps it). */
    private fun dlcShadersMissing(): Boolean {
        val cache = folders.shaderCache(config)
        if (shaderState(cache).second != BuildConfig.SHADER_CACHE_VERSION) return false
        return Dlc.latestInstall(folders.files(config)) > cache.lastModified()
    }

    private fun addDlc(uris: List<Uri>) {
        if (inGame) return  // the game reads the folder
        if (ShaderBuildService.status.state == JobState.RUNNING) {
            toast(getString(R.string.shaders_building))
            return
        }
        if (Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }
        // Already added? Say so first: adding again replaces it.
        val files = folders.files(config)
        Thread {
            val names = Dlc.alreadyAdded(files, uris.flatMap { dlcCandidates(it) })
            runOnUiThread {
                if (isFinishing || isDestroyed) return@runOnUiThread
                if (names.isEmpty()) {
                    startDlcInstall(uris, files)
                } else {
                    dialog()
                        .setTitle(R.string.dlc_already_title)
                        .setMessage(getString(R.string.dlc_already_text, names.joinToString(", ")))
                        .setPositiveButton(R.string.dlc_extract_again) { _, _ -> startDlcInstall(uris, files) }
                        .setNegativeButton(R.string.cancel, null)
                        .show()
                }
            }
        }.start()
    }

    private fun startDlcInstall(uris: List<Uri>, files: File) {
        if (inGame) return
        DlcInstallService.start(this, uris, files)
        showDlcInstall(DlcInstallService.status)
    }

    /** What a picked file may be, for Dlc.alreadyAdded: a package, or the files in a zip. */
    private fun dlcCandidates(uri: Uri): List<Pair<String, String?>> = runCatching {
        val fileName = contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
            ?.use { if (it.moveToFirst()) it.getString(0) else null } ?: uri.lastPathSegment?.substringAfterLast('/') ?: ""
        contentResolver.openFileDescriptor(uri, "r")?.use { fd ->
            FileInputStream(fd.fileDescriptor).channel.use { channel ->
                val head = Dlc.head(channel)
                if (head.size >= 2 && head[0] == 'P'.code.toByte() && head[1] == 'K'.code.toByte()) {
                    Dlc.zipNames(channel).filter { !it.endsWith("/") }.map { it.substringAfterLast('/') to null }
                } else {
                    val display = runCatching { Dlc.readHeader(head, dlcMessages).displayName }.getOrNull()
                    listOf(fileName.substringBeforeLast('.').takeIf { Dlc.isPackageName(it) }.orEmpty().ifEmpty { fileName } to display)
                }
            }
        } ?: emptyList()
    }.getOrDefault(emptyList())

    private val dlcMessages = object : Dlc.Messages {
        override val notPackage = ""
        override val titleUpdate = ""
        override fun otherGame(title: String) = ""
        override fun notAddOn(type: String) = ""
    }

    private fun showDlcInstall(s: DlcInstallService.Status) {
        val running = s.state == JobState.RUNNING
        val progress = findViewById<LinearProgressIndicator>(R.id.dlc_progress)
        progress.isVisible = running
        if (running && s.totalBytes > 0) {
            progress.isIndeterminate = false
            progress.max = 1000
            progress.progress = (s.doneBytes * 1000 / s.totalBytes).toInt()
        }
        val text = DlcInstallService.statusText(this, s)
        findViewById<TextView>(R.id.dlc_status).apply {
            isVisible = text.isNotEmpty()
            this.text = text
        }
        findViewById<Button>(R.id.dlc_add).apply {
            setText(if (running) R.string.cancel else R.string.dlc_add)
            isEnabled = !inGame
        }
        if (running) summaries[Section.DLC]?.text = text
    }

    private fun refreshDlc() {
        val files = folders.files(config)
        findViewById<TextView>(R.id.dlc_path).text = Dlc.folder(files).absolutePath
        showDlcInstall(DlcInstallService.status)
        val list = findViewById<LinearLayout>(R.id.dlc_list)
        list.removeAllViews()
        val running = DlcInstallService.status.state == JobState.RUNNING
        for (d in Dlc.scan(files)) {
            val card = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
            card.addView(TextView(this).apply { setTextAppearance(R.style.Text_Paper_Heading); text = d.name })
            if (d.about != 0) card.addView(hint(getString(d.about)))
            val state = when (d.state) {
                Dlc.State.MISSING -> getString(R.string.dlc_not_added)
                Dlc.State.PACKAGE -> getString(R.string.dlc_not_extracted)
                Dlc.State.EMPTY -> getString(R.string.dlc_empty)
                Dlc.State.INSTALLED -> getString(R.string.dlc_installed, Formatter.formatShortFileSize(this, d.bytes))
            }
            card.addView(body(state).apply {
                if (d.state != Dlc.State.MISSING) {
                    setTextColor(themeColor(this@LauncherActivity,
                        if (d.state == Dlc.State.INSTALLED) R.attr.lc_good else R.attr.lc_bad))
                }
            })
            if (d.state != Dlc.State.MISSING) {
                val armed = dlcConfirm == d.pkg
                card.addView((LayoutInflater.from(this).inflate(R.layout.paper_button, card, false) as Button).apply {
                    text = getString(if (armed) R.string.dlc_remove_confirm else R.string.dlc_remove)
                    isEnabled = !running && !inGame
                    setOnClickListener {
                        if (dlcConfirm != d.pkg) {
                            dlcConfirm = d.pkg
                        } else {
                            dlcConfirm = null
                            toast(getString(if (Dlc.remove(files, d.pkg)) R.string.dlc_removed else R.string.dlc_remove_failed))
                        }
                        refreshDlc()
                        summaries[Section.DLC]?.text = summary(Section.DLC)
                    }
                })
            }
            list.addView(card)
        }
        LauncherArt.applyFonts(list)
    }

    // --- Saves -----------------------------------------------------------------

    private data class Save(val name: String, val profile: String, val folder: File, val header: File,
                            val bytes: Long, val modified: Long, val files: List<File>)

    // As LauncherDialog::ScanSaves: <Files>/<profile xuid>/43430817/00000001/<save>/.
    private fun scanSaves(): List<Save> {
        val files = folders.files(config)
        val profiles = files.listFiles { f -> f.isDirectory && f.name.length == 16 && f.name.all { it.isLetterOrDigit() && it.lowercaseChar() in "0123456789abcdef" } }
            ?: return emptyList()
        return profiles.flatMap { profile ->
            val dir = File(profile, "43430817/00000001")
            (dir.listFiles(File::isDirectory) ?: emptyArray()).map { save ->
                val all = save.walkTopDown().filter(File::isFile).toList()
                Save(save.name, profile.name, save, File(profile, "43430817/Headers/00000001/${save.name}.header"),
                    all.sumOf(File::length), all.maxOfOrNull(File::lastModified) ?: save.lastModified(),
                    (save.listFiles(File::isFile) ?: emptyArray()).sortedBy(File::getName))
            }
        }
    }

    // As the desktop's Game data › Saves: the list of saves (SaveSlots), the
    // one in use first, each with its story and achievements.
    private fun refreshSaves() {
        val list = findViewById<LinearLayout>(R.id.saves_list)
        list.removeAllViews()
        val files = folders.files(config)
        val slots = SaveSlots.list(files)
        if (slots.isEmpty()) {
            list.addView(body(getString(R.string.saves_none)))
            list.addView(labelled(getString(R.string.folder), files.absolutePath))
        }
        val achievements = Achievements.load(files).size
        val episodes = episodes()
        for (slot in slots) {
            val card = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
            card.addView(TextView(this).apply {
                setTextAppearance(R.style.Text_Paper_Heading)
                text = "${slot.number}. " + getString(if (slot.active) R.string.save_in_use else R.string.save_waiting)
            })
            card.addView(labelled(getString(R.string.save_from), slot.source.ifEmpty { getString(R.string.save_from_device) }))
            val modified = slot.save.takeIf(File::isFile)?.lastModified()
            card.addView(labelled(getString(R.string.save_last), modified?.let {
                DateFormat.getDateFormat(this).format(it) + " " + DateFormat.getTimeFormat(this).format(it)
            } ?: getString(R.string.saves_none_short)))
            if (modified != null) {
                card.addView(labelled(getString(R.string.save_size), Formatter.formatShortFileSize(this, slot.save.length())))
            }
            val progress = slot.save.takeIf(File::isFile)?.let(GameProgress::readSave)
            if (progress != null) {
                val (cleared, total) = episodeCount(progress, episodes)
                if (total > 0) card.addView(labelled(getString(R.string.episodes), getString(R.string.episodes_cleared, cleared, total)))
            }
            if (achievements > 0) {
                card.addView(labelled(getString(R.string.page_achievements), "${SaveSlots.countUnlocked(slot.achievements)} / $achievements"))
            }
            val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            fun button(label: Int, onClick: () -> Unit) =
                (LayoutInflater.from(this).inflate(R.layout.paper_button, buttons, false) as Button).apply {
                    (layoutParams as ViewGroup.MarginLayoutParams).marginEnd = (8 * resources.displayMetrics.density).toInt()
                    text = getString(label)
                    setOnClickListener { onClick() }
                    buttons.addView(this)
                }
            if (!slot.active) button(R.string.save_use) { useSlot(slot) }.isEnabled = !inGame
            if (progress != null) button(R.string.section_progress) {
                progressSlot = if (slot.active) "" else slot.id
                showPage(page, Section.PROGRESS)
            }
            button(R.string.save_delete) { deleteSave(slot) }.isEnabled = !(slot.active && inGame)
            card.addView(buttons)
            list.addView(card)
        }
        LauncherArt.applyFonts(list)
        refreshSaveImport()
    }

    /** Game data › Progress shows this slot's story (id); empty: the one in use. */
    private var progressSlot = ""

    /** Achievements' filter: 0 all, 1 unlocked, 2 locked. */
    private var achievementsFilter = 0

    /** Achievements shows this slot's unlocks (id); empty: the one in use. */
    private var achievementsSlot = ""

    /** "2. Saved game (<last saved>)" (the game's fonts have no '#' or '·'): how a slot is named in the save choosers. */
    private fun slotName(slot: SaveSlots.Slot): String {
        val saved = slot.save.takeIf(File::isFile)?.lastModified()?.let {
            DateFormat.getDateFormat(this).format(it) + " " + DateFormat.getTimeFormat(this).format(it)
        } ?: getString(R.string.saves_none_short)
        return "${slot.number}. " + getString(if (slot.active) R.string.save_in_use else R.string.save_waiting) + " ($saved)"
    }

    /** A dropdown of the slots in `box`; `chosen` is the slot's id, empty for the one in use. */
    private fun slotChooser(box: ViewGroup, slots: List<SaveSlots.Slot>, chosen: String, pick: (String) -> Unit) {
        val field = box.getChildAt(0) ?: newDropdown(box).also { box.addView(it) }
        val current = slots.firstOrNull { if (chosen.isEmpty()) it.active else it.id == chosen }
        showDropdown(field.findViewById(R.id.dropdown_text),
            slots.map { slot -> slotName(slot) to { pick(if (slot.active) "" else slot.id) } },
            current?.let(::slotName) ?: "")
    }

    private fun useSlot(slot: SaveSlots.Slot) {
        val error = SaveSlots.use(folders.files(config), slot.id)
        toast(if (error == null) getString(R.string.save_switched) else getString(R.string.save_import_failed, error))
        refreshSaves()
    }

    // --- Saves › Missing your save? ----------------------------------------------

    private fun refreshSaveImport() {
        findViewById<Button>(R.id.save_import).isEnabled = !inGame
        findViewById<TextView>(R.id.save_import_in_game).isVisible = inGame
        val elsewhere = findViewById<LinearLayout>(R.id.saves_elsewhere)
        elsewhere.removeAllViews()
        // The default Files folder, after picking another one, if its save isn't in the list.
        val files = folders.files(config)
        val other = SaveSlots.saveFileIn(folders.defaultFiles)
        if (files == folders.defaultFiles || !other.isFile) return
        val bytes = other.readBytes()
        if (SaveSlots.list(files).any { it.save.isFile && it.save.readBytes().contentEquals(bytes) }) return
        val card = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        card.addView(labelled(getString(R.string.save_elsewhere), other.absolutePath + "\n" +
            DateFormat.getDateFormat(this).format(other.lastModified()) + " " +
            DateFormat.getTimeFormat(this).format(other.lastModified())))
        card.addView((LayoutInflater.from(this).inflate(R.layout.paper_button, card, false) as Button).apply {
            text = getString(R.string.save_add_to_list)
            isEnabled = !inGame
            setOnClickListener {
                val toml = File(folders.defaultFiles, "B13EBABEBABEBABE/achievements/43430817.toml")
                Thread { addSave(bytes, toml.takeIf(File::isFile)?.readBytes(), folders.defaultFiles.absolutePath) }.start()
            }
        })
        elsewhere.addView(card)
        LauncherArt.applyFonts(elsewhere)
    }

    private fun importSaveFrom(tree: Uri) {
        Thread {
            val found = try { findSaveInTree(tree) } catch (e: Exception) { null }
            val bytes = try {
                found?.let { contentResolver.openInputStream(it.save)?.use { s -> s.readBytes() } }
            } catch (e: Exception) {
                null
            }
            if (found == null || bytes == null) {
                runOnUiThread { toast(getString(R.string.save_import_none)) }
            } else {
                val achievements = try {
                    found.achievements?.let { contentResolver.openInputStream(it)?.use { s -> s.readBytes() } }
                } catch (e: Exception) {
                    null
                }
                addSave(bytes, achievements, found.path)
            }
        }.start()
    }

    private class FoundSave(val save: Uri, val achievements: Uri?, val path: String)

    /**
     * The newest SAVEDATA.DAT that reads as a save, up to 5 folders down the
     * picked one, and its profile's unlocks if there
     * (<profile>/achievements/43430817.toml, or one folder up).
     */
    private fun findSaveInTree(tree: Uri): FoundSave? {
        val columns = arrayOf(
            DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_LAST_MODIFIED,
            DocumentsContract.Document.COLUMN_SIZE,
        )
        var best: Uri? = null
        var bestPath = emptyList<String>()
        var bestTime = Long.MIN_VALUE
        val tomls = HashMap<List<String>, Uri>()  // folder path (names) of each achievements/43430817.toml
        var budget = 5000  // a whole drive: stop looking
        fun walk(id: String, path: List<String>, depth: Int) {
            val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id)
            contentResolver.query(children, columns, null, null, null)?.use { c ->
                while (budget-- > 0 && c.moveToNext()) {
                    val child = c.getString(0) ?: continue
                    val name = c.getString(1) ?: ""
                    if (c.getString(2) == DocumentsContract.Document.MIME_TYPE_DIR) {
                        if (depth > 0 && !name.startsWith(".") && name !in listOf("cache", "logs", "traces", "0000000000000000")) {
                            walk(child, path + name, depth - 1)
                        }
                    } else if (name == "43430817.toml" && path.lastOrNull() == "achievements") {
                        tomls[path.dropLast(1)] = DocumentsContract.buildDocumentUriUsingTree(tree, child)
                    } else if (name.equals("SAVEDATA.DAT", ignoreCase = true) && c.getLong(4) < (16L shl 20)) {
                        val time = c.getLong(3)
                        val uri = DocumentsContract.buildDocumentUriUsingTree(tree, child)
                        if ((best == null || time > bestTime) &&
                            contentResolver.openInputStream(uri)?.use { GameProgress.readSave(it.readBytes()) } != null
                        ) {
                            best = uri
                            bestPath = path
                            bestTime = time
                        }
                    }
                }
            }
        }
        val root = DocumentsContract.getTreeDocumentId(tree)
        walk(root, emptyList(), 5)
        val save = best ?: return null
        // <profile>/43430817/00000001/SAVEDATA.DAT/ holds the file.
        val profile = bestPath.dropLast(3)
        val achievements = tomls[profile] ?: tomls[profile.dropLast(1)]
        // "From": the folder picked.
        return FoundSave(save, achievements, StorageAccess.treePath(tree)?.absolutePath ?: root)
    }

    /** On a worker thread: adds `bytes` (a save) as a slot and puts it in use. */
    private fun addSave(bytes: ByteArray, achievements: ByteArray?, source: String) {
        val result = if (GameProgress.readSave(bytes) == null) {
            getString(R.string.save_import_none)
        } else {
            val (error, listed) = SaveSlots.add(folders.files(config), bytes, achievements, source)
            when {
                error != null -> getString(R.string.save_import_failed, error)
                listed -> getString(R.string.save_import_same)
                else -> getString(R.string.save_imported)
            }
        }
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            toast(result)
            refreshSaves()
        }
    }

    private fun deleteSave(slot: SaveSlots.Slot) {
        dialog()
            .setTitle(R.string.save_delete_title)
            .setMessage(if (slot.active) R.string.save_delete_text else R.string.save_delete_slot_text)
            .setPositiveButton(R.string.save_delete) { _, _ ->
                val ok = if (slot.active) {
                    // The save itself (the game starts over); the slot stays, empty.
                    val folder = slot.save.parentFile!!
                    folder.deleteRecursively().also {
                        if (it) File(folder.parentFile!!.parentFile, "Headers/00000001/${folder.name}.header").delete()
                    }
                } else {
                    SaveSlots.delete(folders.files(config), slot.id)
                }
                toast(getString(if (ok) R.string.save_deleted else R.string.save_delete_failed))
                refreshSaves()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun body(text: String) = TextView(this).apply {
        setTextAppearance(R.style.Text_Paper_Body)
        this.text = text
    }

    /** A small label over its value (the desktop's label column, on a phone's width). */
    private fun labelled(label: String, value: String) = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(0, (6 * resources.displayMetrics.density).toInt(), 0, 0)
        addView(TextView(context).apply { setTextAppearance(R.style.Text_Paper_Label); text = label })
        addView(TextView(context).apply { setTextAppearance(R.style.Text_Paper_Path); text = value; setTextIsSelectable(true) })
    }

    // --- Game data › Progress ------------------------------------------------------

    private fun language() = config.int("language", 1)

    private fun episodes(): List<GameProgress.Episode> =
        gameFolder()?.takeIf { gameFound() }?.let { GameProgress.episodes(it, language()) } ?: emptyList()

    /** The progress of the slot chosen in Saves (progressSlot), else the one in use. */
    private fun shownProgress(): GameProgress.Summary? {
        val slots = SaveSlots.list(folders.files(config))
        val slot = slots.firstOrNull { if (progressSlot.isEmpty()) it.active else it.id == progressSlot }
            ?: slots.firstOrNull { it.active }.also { progressSlot = "" }
        return slot?.save?.takeIf(File::isFile)?.let(GameProgress::readSave)
    }

    // The hidden True Episode 18 (18_B) only counts once it is reached.
    private fun episodeCount(progress: GameProgress.Summary, episodes: List<GameProgress.Episode>): Pair<Int, Int> {
        var total = 0
        var cleared = 0
        for (e in episodes) {
            val r = progress.stories.firstOrNull { it.id == e.id }
            if (e.number.endsWith("_B") && r?.reached != true) continue
            total++
            if (r?.cleared == true) cleared++
        }
        return cleared to total
    }

    // As LauncherDialog::DrawStory: the totals, then the episodes reached so
    // far (later titles are spoilers) with their best rank per difficulty.
    private fun refreshProgress() {
        extractPictures()
        val list = findViewById<LinearLayout>(R.id.progress_list)
        list.removeAllViews()
        // Several saves with a story: which one (the one in use, or one waiting in the list).
        val withStory = SaveSlots.list(folders.files(config)).filter { it.save.isFile && GameProgress.readSave(it.save) != null }
        val progress = shownProgress()
        if (withStory.size > 1) {
            list.addView(android.widget.FrameLayout(this).apply {
                slotChooser(this, withStory, progressSlot) { progressSlot = it; refreshProgress() }
            })
        }
        if (progress == null) {
            list.addView(body(getString(R.string.saves_none)))
            LauncherArt.applyFonts(list)
            return
        }
        val dp = resources.displayMetrics.density
        val episodes = episodes()
        val difficulties = arrayOf(R.string.easy, R.string.normal, R.string.hard)
        val (cleared, total) = episodeCount(progress, episodes)
        if (total > 0) {
            list.addView(labelled(getString(R.string.episodes), getString(R.string.episodes_cleared, cleared, total)))
            list.addView(LinearProgressIndicator(this).apply {
                this.max = total
                this.progress = cleared
                trackThickness = (8 * dp).toInt()
                trackColor = themeColor(context, R.attr.lc_field)
                setIndicatorColor(themeColor(context, R.attr.lc_mark))
                setPadding(0, (6 * dp).toInt(), 0, 0)
            })
        }
        if (progress.difficulty >= 0) {
            list.addView(labelled(getString(R.string.difficulty), getString(difficulties[progress.difficulty])))
        }
        list.addView(labelled(getString(R.string.battle_points), progress.battlePoints.toString()))
        list.addView(labelled(getString(R.string.enemies_defeated), progress.enemiesDefeated.toString()))
        if (episodes.isEmpty()) {
            list.addView(hint(getString(R.string.episodes_no_game)))
            LauncherArt.applyFonts(list)
            return
        }
        fun ranks(r: GameProgress.StoryRecord) = (0 until GameProgress.DIFFICULTIES).joinToString("   ") { d ->
            getString(difficulties[d]) + " " + r.rank[d].ifEmpty { "–" }
        }
        // As the desktop's cards: the episode's round picture on the left
        // (extracted by the game at start; none until then), larger on a wide
        // screen; the number and title, then the rank on each difficulty.
        val files = folders.files(config)
        val wide = screenWidthDp >= 600
        val pictureSize = ((if (wide) 76 else 60) * dp).toInt()
        val pictures = GameProgress.picturesDir(this)
        fun episodeRow(id: Int, number: String, title: String, r: GameProgress.StoryRecord) =
            LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = android.view.Gravity.CENTER_VERTICAL
                background = ContextCompat.getDrawable(context, R.drawable.row_background)
                val pad = ((if (wide) 10 else 8) * dp).toInt()
                setPadding(pad, pad, (14 * dp).toInt(), pad)
                layoutParams = LinearLayout.LayoutParams(-1, -2).apply { topMargin = (8 * dp).toInt() }
                alpha = if (r.cleared) 1f else 0.75f
                GameProgress.picture(pictures, id)?.let { picture ->
                    addView(ImageView(context).apply {
                        layoutParams = LinearLayout.LayoutParams(pictureSize, pictureSize).apply {
                            marginEnd = ((if (wide) 14 else 10) * dp).toInt()
                        }
                        scaleType = ImageView.ScaleType.FIT_CENTER
                        setImageBitmap(picture)
                        if (!r.cleared) imageAlpha = 153
                        importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
                    })
                }
                addView(LinearLayout(context).apply {
                    orientation = LinearLayout.VERTICAL
                    layoutParams = LinearLayout.LayoutParams(0, -2, 1f)
                    addView(TextView(context).apply {
                        setTextAppearance(R.style.Text_Paper_RowTitle)
                        text = if (title.isEmpty()) number else "$number · $title"
                    })
                    addView(TextView(context).apply { setTextAppearance(R.style.Text_Paper_Hint); text = ranks(r) })
                })
            }
        val roman = arrayOf("", "I", "II", "III", "IV")
        var part = 0
        for (e in episodes) {
            val r = progress.stories.firstOrNull { it.id == e.id } ?: continue
            if (!r.reached) continue
            if (e.part != part) {
                part = e.part
                list.addView(TextView(this).apply {
                    setTextAppearance(R.style.Text_Paper_Heading)
                    text = getString(R.string.part, roman.getOrElse(part) { "" })
                    setPadding(0, (14 * dp).toInt(), 0, 0)
                })
            }
            var number = getString(R.string.episode, e.number.substringBefore('_'))
            if (e.number.endsWith("_B")) number += " (" + getString(R.string.true_episode) + ")"
            list.addView(episodeRow(e.id, number, e.title, r))
        }
        // Episodes that aren't in the main list (downloadable ones), once reached.
        val game = gameFolder()
        val extras = progress.stories.filter { r -> r.reached && episodes.none { it.id == r.id } }
        if (extras.isNotEmpty() && game != null) {
            list.addView(TextView(this).apply {
                setTextAppearance(R.style.Text_Paper_Heading)
                setText(R.string.extra)
                setPadding(0, (14 * dp).toInt(), 0, 0)
            })
            for (r in extras) list.addView(episodeRow(r.id, getString(R.string.extra), GameProgress.title(game, language(), r.id), r))
        }
        LauncherArt.applyFonts(list)
    }

    /**
     * Progress's round pictures, with the game folder (and the add-ons)
     * known: read off the UI thread, then Progress again. Once per game,
     * Files folder and add-ons in a run (GameProgress.extractPictures says
     * when nothing changed).
     */
    private fun extractPictures() {
        val game = gameFolder()?.takeIf { gameFound() } ?: return
        val files = folders.files(config)
        val key = "${game.absolutePath}|${files.absolutePath}|${Dlc.latestInstall(files)}"
        if (key == picturesTried) return
        picturesTried = key
        Thread {
            val result = GameProgress.extractPictures(game, files, GameProgress.picturesDir(this))
            if (result == null) return@Thread
            if (result.isNotEmpty()) Log.w("AsuraLauncher", "Chapter pictures: $result")
            runOnUiThread {
                if (isFinishing || isDestroyed) return@runOnUiThread
                // The game's cursor came with them (MenuNav.kt CursorLook.gameArt).
                if (cursorArt == null) setUpNav()
                if (section == Section.PROGRESS) refreshProgress()
            }
        }.start()
    }

    // --- Achievements -------------------------------------------------------------

    private val iconCache = HashMap<String, android.graphics.Bitmap?>()

    // As LauncherDialog::DrawAchievements (its list view): the count, a
    // filter, then icon, name, description, date.
    private fun refreshAchievements() {
        val files = folders.files(config)
        // Several saves: whose unlocks (the one in use, or one waiting in the list).
        val slots = SaveSlots.list(files)
        val chosen = slots.firstOrNull { !it.active && it.id == achievementsSlot }
        if (chosen == null) achievementsSlot = ""
        findViewById<ViewGroup>(R.id.achievements_slots).apply {
            isVisible = slots.size > 1
            if (slots.size > 1) slotChooser(this, slots, achievementsSlot) { achievementsSlot = it; refreshAchievements() }
        }
        val all = Achievements.load(files, chosen?.achievements)
        val list = findViewById<LinearLayout>(R.id.achievements_list)
        list.removeAllViews()
        val summary = findViewById<TextView>(R.id.achievements_summary)
        val bar = findViewById<LinearProgressIndicator>(R.id.achievements_bar)
        val filter = findViewById<View>(R.id.achievements_controls)
        if (all.isEmpty()) {
            summary.text = getString(if (!gameFound()) R.string.achievements_no_game else R.string.achievements_missing)
            bar.isVisible = false
            filter.isVisible = false
            return
        }
        bar.isVisible = true
        filter.isVisible = true
        val unlocked = all.filter { it.unlocked }
        summary.text = getString(R.string.achievements_summary, unlocked.size, all.size)
        bar.max = all.size
        bar.progress = unlocked.size
        if (Achievements.cachedLanguage(files) != language()) {
            list.addView(hint(getString(R.string.achievements_language)))
        }
        // All, Unlocked, Locked: a dropdown.
        val filters = listOf(R.string.filter_all, R.string.filter_unlocked, R.string.filter_locked).map(::getString)
        showDropdown(R.id.achievements_filter_select,
            filters.mapIndexed { i, name -> name to { achievementsFilter = i; refreshAchievements() } },
            filters[achievementsFilter])
        val shown = when (achievementsFilter) {
            1 -> unlocked
            2 -> all.filter { !it.unlocked }
            else -> all
        }
        val dp = resources.displayMetrics.density
        val grey = android.graphics.ColorMatrixColorFilter(android.graphics.ColorMatrix().apply { setSaturation(0f) })
        fun icon(a: Achievements.Achievement, size: Int) = ImageView(this).apply {
            setImageBitmap(iconCache.getOrPut(a.icon.path) { android.graphics.BitmapFactory.decodeFile(a.icon.path) })
            if (!a.unlocked) {
                colorFilter = grey
                imageAlpha = 140
            }
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            layoutParams = LinearLayout.LayoutParams(size, size)
        }
        if (config["achievements_view"] == "grid") {
            // As the desktop's grid: icon on top, then name, description,
            // date; as many ~160dp columns as fit, each row as tall as its
            // tallest card.
            val gap = (10 * dp).toInt()
            val widthDp = screenWidthDp - 32  // the page's margins
            val columns = maxOf(2, (widthDp + 10) / (160 + 10))
            for (first in shown.indices step columns) {
                val row = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    isBaselineAligned = false
                }
                for (i in first until first + columns) {
                    val a = shown.getOrNull(i)
                    val lp = LinearLayout.LayoutParams(0, -1, 1f).apply { if (i > first) marginStart = gap }
                    if (a == null) {
                        row.addView(android.widget.Space(this), lp)
                        continue
                    }
                    val card = LinearLayout(this).apply {
                        orientation = LinearLayout.VERTICAL
                        gravity = android.view.Gravity.CENTER_HORIZONTAL
                        background = ContextCompat.getDrawable(context, R.drawable.row_background)
                        setPadding((10 * dp).toInt(), (12 * dp).toInt(), (10 * dp).toInt(), (12 * dp).toInt())
                        if (!a.unlocked) alpha = 0.8f
                    }
                    card.addView(icon(a, (72 * dp).toInt()).apply {
                        (layoutParams as LinearLayout.LayoutParams).bottomMargin = (8 * dp).toInt()
                    })
                    card.addView(TextView(this).apply {
                        setTextAppearance(R.style.Text_Paper_RowTitle)
                        gravity = android.view.Gravity.CENTER_HORIZONTAL
                        text = a.name
                        if (!a.unlocked) setTextColor(themeColor(context, R.attr.lc_panel_text_dim))
                    })
                    card.addView(TextView(this).apply {
                        setTextAppearance(R.style.Text_Paper_Body)
                        gravity = android.view.Gravity.CENTER_HORIZONTAL
                        text = if (a.unlocked) a.description else a.lockedDescription
                        if (!a.unlocked) setTextColor(themeColor(context, R.attr.lc_panel_text_dim))
                    })
                    a.unlockedMillis?.let { ms ->
                        card.addView(TextView(this).apply {
                            setTextAppearance(R.style.Text_Paper_Hint)
                            gravity = android.view.Gravity.CENTER_HORIZONTAL
                            setPadding(0, (6 * dp).toInt(), 0, 0)
                            text = DateFormat.getDateFormat(context).format(ms)
                        })
                    }
                    row.addView(card, lp)
                }
                list.addView(row)
            }
            addResetAchievements(list, unlocked.isNotEmpty(), chosen?.achievements)
            LauncherArt.applyFonts(list)
            return
        }
        for (a in shown) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                background = ContextCompat.getDrawable(context, R.drawable.row_background)
                setPadding((10 * dp).toInt(), (10 * dp).toInt(), (12 * dp).toInt(), (10 * dp).toInt())
            }
            row.addView(icon(a, (56 * dp).toInt()).apply {
                (layoutParams as LinearLayout.LayoutParams).marginEnd = (12 * dp).toInt()
            })
            val text = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, -2, 1f)
            }
            text.addView(TextView(this).apply {
                setTextAppearance(R.style.Text_Paper_RowTitle)
                this.text = a.name
                if (!a.unlocked) setTextColor(themeColor(context, R.attr.lc_panel_text_dim))
            })
            text.addView(TextView(this).apply {
                setTextAppearance(R.style.Text_Paper_Body)
                this.text = if (a.unlocked) a.description else a.lockedDescription
                if (!a.unlocked) setTextColor(themeColor(context, R.attr.lc_panel_text_dim))
            })
            a.unlockedMillis?.let { ms ->
                text.addView(TextView(this).apply {
                    setTextAppearance(R.style.Text_Paper_Hint)
                    this.text = DateFormat.getDateFormat(context).format(ms)
                })
            }
            row.addView(text)
            if (!a.unlocked) row.alpha = 0.8f
            list.addView(row)
        }
        addResetAchievements(list, unlocked.isNotEmpty(), chosen?.achievements)
        LauncherArt.applyFonts(list)
    }

    /**
     * Under the list, as the desktop's: Reset achievements... locks them all
     * again in the launcher's record (the save's progress stays). Not over
     * the running game: it keeps its unlocks and would write them back.
     */
    private fun addResetAchievements(list: LinearLayout, anyUnlocked: Boolean, slotFile: File?) {
        if (!anyUnlocked) return
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, (8 * resources.displayMetrics.density).toInt(), 0, 0)
        }
        box.addView(Button(this, null, 0, R.style.Widget_Paper_Button).apply {
            setText(R.string.achievements_reset)
            isEnabled = !inGame
            setOnClickListener {
                dialog()
                    .setTitle(R.string.achievements_reset_title)
                    .setMessage(R.string.achievements_reset_text)
                    .setPositiveButton(R.string.reset) { _, _ ->
                        val failed = Achievements.reset(folders.files(config), slotFile)
                        toast(if (failed == null) getString(R.string.achievements_reset_done)
                              else getString(R.string.achievements_reset_failed, failed))
                        refreshAchievements()
                    }
                    .setNegativeButton(R.string.cancel, null)
                    .show()
            }
        }, LinearLayout.LayoutParams(-2, -2))
        box.addView(hint(getString(if (inGame) R.string.achievements_reset_in_game else R.string.achievements_reset_hint)))
        list.addView(box)
    }

    // --- Logs ------------------------------------------------------------------

    private fun logDir() = File(folders.files(config), "logs")

    private fun logFiles(): List<File> =
        (logDir().listFiles { f -> f.isFile && f.name.endsWith(".log") } ?: emptyArray()).sortedByDescending(File::lastModified)

    private fun refreshLogs() {
        findViewById<TextView>(R.id.logs_path).text = logDir().absolutePath
        val list = findViewById<LinearLayout>(R.id.logs_list)
        list.removeAllViews()
        val logs = logFiles()
        if (logs.isEmpty()) list.addView(body(getString(R.string.logs_none)))
        for (log in logs) {
            val when_ = DateFormat.getDateFormat(this).format(log.lastModified()) + " " +
                DateFormat.getTimeFormat(this).format(log.lastModified())
            list.addView(row(log.name, "${Formatter.formatShortFileSize(this, log.length())} · $when_",
                share = { shareLog(log) }) { showLog(log) })
        }
        LauncherArt.applyFonts(list)
    }

    /**
     * Part of a text file in a dialog: a long TextView stutters, so only its
     * last 48 KB (a log: the end is what matters) or first 48 KB (a trace),
     * read off the UI thread. Share sends the whole file (share()).
     */
    private fun showLog(log: File, fromStart: Boolean = false, share: () -> Unit = { shareLog(log) }) {
        val limit = 48 * 1024L
        Thread {
            var length = 0L
            val text = try {
                RandomAccessFile(log, "r").use { f ->
                    length = f.length()
                    val start = if (fromStart) 0L else maxOf(0L, length - limit)
                    f.seek(start)
                    val bytes = ByteArray(minOf(limit, length - start).toInt())
                    f.readFully(bytes)
                    val s = String(bytes, Charsets.UTF_8)
                    when {
                        length <= limit -> s
                        fromStart -> s.substringBeforeLast('\n') + "\n…"
                        else -> "…\n" + s.substringAfter('\n')
                    }
                }
            } catch (e: Exception) {
                e.message ?: e.toString()
            }
            runOnUiThread {
                if (isFinishing || isDestroyed) return@runOnUiThread
                val dp = resources.displayMetrics.density
                val pad = (16 * dp).toInt()
                val content = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
                if (length > limit) {
                    val part = Formatter.formatShortFileSize(this, limit)
                    val whole = Formatter.formatShortFileSize(this, length)
                    content.addView(TextView(this).apply {
                        setTextAppearance(R.style.Text_Paper_Hint)
                        this.text = getString(if (fromStart) R.string.log_part_start else R.string.log_part_end, part, whole)
                        setPadding(pad, (8 * dp).toInt(), pad, 0)
                    })
                }
                content.addView(TextView(this).apply {
                    this.text = text
                    typeface = Typeface.MONOSPACE
                    textSize = 11f
                    setTextIsSelectable(true)
                    setPadding(pad, (8 * dp).toInt(), pad, (8 * dp).toInt())
                })
                val scroll = ScrollView(this).apply { addView(content) }
                dialog()
                    .setTitle(log.name)
                    .setView(scroll)
                    .setPositiveButton(R.string.log_share) { _, _ -> share() }
                    .setNegativeButton(R.string.close, null)
                    .show()
                if (!fromStart) scroll.post { scroll.fullScroll(View.FOCUS_DOWN) }
            }
        }.start()
    }

    private fun shareLog(log: File) {
        try {
            val uri = FileProvider.getUriForFile(this, "$packageName.files", log)
            startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND).apply {
                type = "text/plain"
                putExtra(Intent.EXTRA_STREAM, uri)
                putExtra(Intent.EXTRA_SUBJECT, log.name)
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            }, log.name))
        } catch (e: Exception) {
            toast(e.message ?: e.toString())
        }
    }

    // --- Report an issue › Report -------------------------------------------

    // Logs and traces: last, all, none, or the picked ones (file names).
    /** Which logs (or traces) go in the report: each says which files, and its hint. */
    private enum class ReportMode {
        LAST {
            override fun chosen(files: List<File>, picked: Set<String>) = files.take(1)
            override fun hint(c: Context, last: Int, picked: Set<String>) = c.getString(last)
        },
        ALL {
            override fun chosen(files: List<File>, picked: Set<String>) = files
        },
        NONE {
            override fun chosen(files: List<File>, picked: Set<String>) = emptyList<File>()
        },
        CUSTOM {
            override fun chosen(files: List<File>, picked: Set<String>) = files.filter { it.name in picked }
            override fun hint(c: Context, last: Int, picked: Set<String>) = c.getString(R.string.report_picked, picked.size)
        };

        /** The files to send, newest first in [files]; [picked]: those ticked. */
        abstract fun chosen(files: List<File>, picked: Set<String>): List<File>
        /** The line under the choice ([last]: what the Last one says); empty for none. */
        open fun hint(c: Context, last: Int, picked: Set<String>) = ""
    }
    private var reportLogs = ReportMode.LAST
    private var reportTraces = ReportMode.LAST
    private val pickedLogs = HashSet<String>()
    private val pickedTraces = HashSet<String>()
    private var reportZip: File? = null
    private var reportRunning = false

    private fun setUpReport() {
        fun chips(group: Int, last: Int, all: Int, none: Int, custom: Int, set: (ReportMode) -> Unit, pick: () -> Unit) {
            findViewById<ChipGroup>(group).setOnCheckedStateChangeListener { _, ids ->
                if (binding) return@setOnCheckedStateChangeListener
                set(when {
                    all in ids -> ReportMode.ALL
                    none in ids -> ReportMode.NONE
                    custom in ids -> ReportMode.CUSTOM
                    else -> ReportMode.LAST
                })
                refreshReport()
            }
            // Custom: pick the files (again, when already chosen).
            findViewById<Chip>(custom).setOnClickListener { pick() }
        }
        chips(R.id.report_logs_chips, R.id.report_logs_last, R.id.report_logs_all, R.id.report_logs_none,
            R.id.report_logs_custom, { reportLogs = it }) { pickFiles(logFiles(), pickedLogs, R.string.section_logs) }
        chips(R.id.report_traces_chips, R.id.report_traces_last, R.id.report_traces_all, R.id.report_traces_none,
            R.id.report_traces_custom, { reportTraces = it }) { pickFiles(traceFiles(), pickedTraces, R.string.section_traces) }
        findViewById<Button>(R.id.report_make).setOnClickListener { makeReport() }
        findViewById<Button>(R.id.report_share).setOnClickListener {
            reportZip?.let { shareFiles(listOf(it), it.name) }
        }
    }

    private fun pickFiles(files: List<File>, picked: MutableSet<String>, title: Int) {
        if (files.isEmpty()) {
            toast(getString(R.string.report_none_yet))
            return
        }
        val names = files.map { it.name }
        val checked = BooleanArray(names.size) { names[it] in picked }
        val labels = files.map { "${it.name} · ${Formatter.formatShortFileSize(this, it.length())}" }.toTypedArray()
        dialog()
            .setTitle(title)
            .setMultiChoiceItems(labels, checked) { _, i, on -> checked[i] = on }
            .setPositiveButton(android.R.string.ok) { _, _ ->
                picked.clear()
                names.forEachIndexed { i, name -> if (checked[i]) picked += name }
                refreshReport()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun refreshReport() {
        val was = binding
        binding = true
        try {
            findViewById<MaterialSwitch>(R.id.report_detailed_logs).isChecked = config.bool("detailed_logs", false)
            fun hint(view: Int, mode: ReportMode, last: Int, picked: Set<String>) {
                findViewById<TextView>(view).apply {
                    text = mode.hint(this@LauncherActivity, last, picked)
                    isVisible = text.isNotEmpty()
                }
            }
            hint(R.id.report_logs_hint, reportLogs, R.string.report_logs_last, pickedLogs)
            hint(R.id.report_traces_hint, reportTraces, R.string.report_traces_last, pickedTraces)
            findViewById<ChipGroup>(R.id.report_logs_chips).check(listOf(R.id.report_logs_last, R.id.report_logs_all,
                R.id.report_logs_none, R.id.report_logs_custom)[reportLogs.ordinal])
            findViewById<ChipGroup>(R.id.report_traces_chips).check(listOf(R.id.report_traces_last, R.id.report_traces_all,
                R.id.report_traces_none, R.id.report_traces_custom)[reportTraces.ordinal])
        } finally {
            binding = was
        }
        findViewById<Button>(R.id.report_make).isEnabled = !reportRunning
    }

    private fun chosen(files: List<File>, mode: ReportMode, picked: Set<String>) = mode.chosen(files, picked)

    /** As the desktop's Make the report: <Files>/reports/asura_wrath_report_<date>.zip. */
    private fun makeReport() {
        val entries = ArrayList<Pair<String, Any>>()  // name in the zip -> File or String
        if (findViewById<MaterialSwitch>(R.id.report_system).isChecked) {
            entries += "system.txt" to DeviceInfo.copyText(this)
            // The last game file check (src/game/game_check.h), from a debug run or an extraction.
            val check = File(folders.files(config), "cache/game_check.txt")
            if (check.isFile) entries += "game_check.txt" to check
        }
        if (findViewById<MaterialSwitch>(R.id.report_settings).isChecked && folders.config.isFile) {
            entries += "launcher.cfg" to folders.config
        }
        // What went in (or why a wanted part didn't) goes under the result,
        // so a report missing its log says where it looked.
        val notes = ArrayList<String>()
        val logs = logFiles()
        if (reportLogs != ReportMode.NONE && logs.isEmpty()) notes += "${logDir().absolutePath}: ${getString(R.string.logs_none)}"
        val traces = traceFiles()
        if (reportTraces != ReportMode.NONE && traces.isEmpty()) notes += "${traceDir().absolutePath}: ${getString(R.string.traces_none)}"
        Log.i(AppFolders.TAG, "report: logs ${reportLogs} of ${logs.size} in ${logDir()}, traces ${reportTraces} of ${traces.size} in ${traceDir()}")
        for (log in chosen(logs, reportLogs, pickedLogs)) entries += "logs/${log.name}" to log
        for (trace in chosen(traces, reportTraces, pickedTraces)) {
            entries += "traces/${trace.name}" to trace
            val picture = File(trace.parentFile, trace.nameWithoutExtension + ".png")
            if (picture.isFile) entries += "traces/${picture.name}" to picture
        }
        if (findViewById<MaterialSwitch>(R.id.report_save).isChecked) {
            for (save in scanSaves()) {
                for (file in save.folder.walkTopDown().filter(File::isFile)) {
                    entries += "save/${save.profile}/${save.name}/${file.relativeTo(save.folder).invariantSeparatorsPath}" to file
                }
                if (save.header.isFile) entries += "save/${save.profile}/${save.header.name}" to save.header
            }
        }
        reportRunning = true
        reportZip = null
        findViewById<Button>(R.id.report_share).isVisible = false
        findViewById<Button>(R.id.report_make).isEnabled = false
        findViewById<TextView>(R.id.report_status).setText(R.string.report_writing)
        writeReportZip(entries, notes) { zip, error, packed, allNotes ->
            reportRunning = false
            findViewById<Button>(R.id.report_make).isEnabled = true
            val status = findViewById<TextView>(R.id.report_status)
            if (zip != null) {
                reportZip = zip
                status.text = (listOf(getString(R.string.report_done, zip.absolutePath,
                    Formatter.formatShortFileSize(this, zip.length()))) + packed + allNotes).joinToString("\n")
                findViewById<Button>(R.id.report_share).isVisible = true
            } else {
                status.text = getString(R.string.report_failed, error)
            }
        }
    }

    /**
     * Writes <Files>/reports/asura_wrath_report_<date>.zip on a thread
     * (name in the zip -> File or text); `done` on the UI thread with the zip
     * (null and the error if it failed), what went in and the notes.
     */
    private fun writeReportZip(entries: List<Pair<String, Any>>, notes: MutableList<String> = ArrayList(),
                               done: (File?, String?, List<String>, List<String>) -> Unit) {
        val stamp = java.text.SimpleDateFormat("yyyy-MM-dd_HH-mm-ss", Locale.ROOT).format(java.util.Date())
        val zip = File(folders.files(config), "reports/asura_wrath_report_$stamp.zip")
        val packed = ArrayList<String>()
        Thread {
            val error = try {
                zip.parentFile?.mkdirs()
                java.util.zip.ZipOutputStream(zip.outputStream().buffered()).use { out ->
                    for ((name, source) in entries) {
                        val entry = java.util.zip.ZipEntry(name)
                        if (source is File) {
                            if (!source.canRead()) {
                                notes += "${source.absolutePath}: not readable"
                                continue
                            }
                            entry.time = source.lastModified()
                            out.putNextEntry(entry)
                            source.inputStream().use { it.copyTo(out) }
                        } else {
                            out.putNextEntry(entry)
                            out.write(source.toString().toByteArray())
                        }
                        out.closeEntry()
                        packed += name
                    }
                }
                null
            } catch (e: Exception) {
                zip.delete()
                e.message ?: e.toString()
            }
            Log.i(AppFolders.TAG, "report: ${if (error == null) zip.absolutePath else "failed: $error"}")
            runOnUiThread { done(if (error == null) zip else null, error, packed, notes) }
        }.start()
    }

    // --- Report an issue › Traces; Logs' and Traces' folder buttons -------------------

    private fun traceDir() = File(folders.files(config), "traces")

    // MANTRA_TRACE_TRIGGER (asura_wrath_app.h: <Files>/cache/trace.now): the
    // game traces the frame after it finds the file, and deletes it.
    private fun traceTrigger() = File(folders.files(config), "cache/trace.now")

    // <date>_<time>_frame<N>.log, newest first.
    private fun traceFiles(): List<File> =
        (traceDir().listFiles { f -> f.isFile && f.name.endsWith(".log") && f.name.contains("_frame") } ?: emptyArray())
            .sortedByDescending { it.name }

    private fun setUpFiles() {
        findViewById<Button>(R.id.logs_open).setOnClickListener { openFolder(logDir()) }
        findViewById<Button>(R.id.traces_open).setOnClickListener { openFolder(traceDir()) }
        findViewById<Button>(R.id.logs_delete).setOnClickListener {
            // In game, its own log stays (it is being written).
            val logs = logFiles().let { if (inGame) it.drop(1) else it }
            deleteAll(logs, R.string.delete_logs_title) { refreshLogs() }
        }
        findViewById<Button>(R.id.traces_delete).setOnClickListener {
            val files = traceDir().listFiles { f -> f.isFile } ?: emptyArray()
            deleteAll(files.toList(), R.string.delete_traces_title) { refreshTraces() }
        }
        setUpReport()
    }

    /** In game: asks for a trace, then resumes (the game traces the frame after). */
    private fun traceNextFrame() {
        val trigger = traceTrigger()
        try {
            trigger.parentFile?.mkdirs()
            trigger.writeText("1\n")
        } catch (e: Exception) {
            toast(e.message ?: e.toString())
            return
        }
        toast(getString(R.string.trace_on_resume))
        resume()
    }

    private fun refreshTraces() {
        findViewById<TextView>(R.id.traces_path).text = traceDir().absolutePath
        val list = findViewById<LinearLayout>(R.id.traces_list)
        list.removeAllViews()
        val traces = traceFiles()
        if (traces.isEmpty()) list.addView(body(getString(R.string.traces_none)))
        for (trace in traces) {
            val frame = trace.nameWithoutExtension.substringAfterLast("_frame")
            val picture = File(trace.parentFile, trace.nameWithoutExtension + ".png")
            val when_ = DateFormat.getDateFormat(this).format(trace.lastModified()) + " " +
                DateFormat.getTimeFormat(this).format(trace.lastModified())
            val details = listOfNotNull(getString(R.string.trace_frame, frame),
                Formatter.formatShortFileSize(this, trace.length()),
                getString(R.string.picture).takeIf { picture.isFile }).joinToString(" · ")
            list.addView(row(when_, details, share = { shareTrace(trace, picture) }) { showTrace(trace, picture) })
        }
        LauncherArt.applyFonts(list)
    }

    private fun showTrace(trace: File, picture: File) {
        val actions = ArrayList<Pair<String, () -> Unit>>()
        actions += getString(R.string.trace_read) to { showLog(trace, fromStart = true) { shareTrace(trace, picture) } }
        if (picture.isFile) actions += getString(R.string.picture) to { viewFile(picture, "image/png") }
        actions += getString(R.string.log_share) to { shareTrace(trace, picture) }
        actions += getString(R.string.save_delete) to {
            deleteAll(listOfNotNull(trace, picture.takeIf { it.isFile }), R.string.delete_trace_title) { refreshTraces() }
        }
        dialog()
            .setTitle(trace.name)
            .setItems(actions.map { it.first }.toTypedArray()) { _, i -> actions[i].second() }
            .setNegativeButton(R.string.close, null)
            .show()
    }

    /** A trace and, if it has one, its picture. */
    private fun shareTrace(trace: File, picture: File) =
        shareFiles(listOfNotNull(trace, picture.takeIf { it.isFile }), trace.name)

    private fun deleteAll(files: List<File>, title: Int, done: () -> Unit) {
        if (files.isEmpty()) {
            toast(getString(R.string.nothing_to_delete))
            return
        }
        dialog()
            .setTitle(title)
            .setMessage(resources.getQuantityString(R.plurals.delete_files, files.size, files.size))
            .setPositiveButton(R.string.save_delete) { _, _ ->
                val failed = files.count { !it.delete() }
                if (failed > 0) toast(getString(R.string.delete_failed, failed))
                done()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun viewFile(file: File, mime: String) {
        try {
            val uri = FileProvider.getUriForFile(this, "$packageName.files", file)
            startActivity(Intent(Intent.ACTION_VIEW).setDataAndType(uri, mime).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION))
        } catch (e: Exception) {
            toast(e.message ?: e.toString())
        }
    }

    private fun shareFiles(files: List<File>, title: String) {
        try {
            val uris = ArrayList(files.map { FileProvider.getUriForFile(this, "$packageName.files", it) })
            val intent = if (uris.size == 1) {
                Intent(Intent.ACTION_SEND).putExtra(Intent.EXTRA_STREAM, uris[0])
            } else {
                Intent(Intent.ACTION_SEND_MULTIPLE).putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris)
            }
            intent.type = "*/*"
            intent.putExtra(Intent.EXTRA_SUBJECT, title)
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            startActivity(Intent.createChooser(intent, title))
        } catch (e: Exception) {
            toast(e.message ?: e.toString())
        }
    }

    /**
     * Opens a folder in the phone's file manager. Android keeps other apps
     * out of Android/data, so where none can open it, its path is copied
     * for pasting into one that can (or a computer over USB).
     */
    private fun openFolder(dir: File) {
        dir.mkdirs()
        val storage = android.os.Environment.getExternalStorageDirectory().absolutePath
        val inAppData = dir.absolutePath.contains("/Android/data/")
        if (!inAppData && dir.absolutePath.startsWith("$storage/")) {
            val id = "primary:" + dir.absolutePath.removePrefix("$storage/")
            val uri = android.provider.DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", id)
            try {
                startActivity(Intent(Intent.ACTION_VIEW)
                    .setDataAndType(uri, android.provider.DocumentsContract.Document.MIME_TYPE_DIR)
                    .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION))
                return
            } catch (e: Exception) {
            }
        }
        val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as android.content.ClipboardManager
        clipboard.setPrimaryClip(android.content.ClipData.newPlainText(dir.name, dir.absolutePath))
        toast(getString(R.string.folder_path_copied, dir.absolutePath))
    }

    // --- Controls --------------------------------------------------------------

    private lateinit var setups: SdlPad.Setups
    private lateinit var setup: ControllerSetup
    private lateinit var remap: ButtonRemap

    /** A list that never filters: AutoCompleteTextView filters by the text it shows. */
    private fun choiceAdapter(names: List<String>) = object : ArrayAdapter<String>(this, R.layout.dropdown_item, names) {
        override fun getView(position: Int, convertView: View?, parent: ViewGroup): View =
            super.getView(position, convertView, parent).also {
                (it as TextView).typeface = LauncherArt.regularFont(context)
            }
        override fun getFilter() = object : android.widget.Filter() {
            override fun performFiltering(constraint: CharSequence?) =
                FilterResults().apply { values = names; count = names.size }
            override fun publishResults(constraint: CharSequence?, results: FilterResults?) = notifyDataSetChanged()
        }
    }

    /** A dropdown: `choices` (name, what picking it does), `current` shown. */
    private fun showDropdown(id: Int, choices: List<Pair<String, () -> Unit>>, current: String) =
        showDropdown(findViewById<MaterialAutoCompleteTextView>(id), choices, current)

    @Suppress("UNCHECKED_CAST")
    private fun showDropdown(view: MaterialAutoCompleteTextView, choices: List<Pair<String, () -> Unit>>, current: String) {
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
    private fun newDropdown(parent: ViewGroup): View =
        layoutInflater.inflate(R.layout.dropdown_field, parent, false)

    /**
     * Menu button and Trace button (as the desktop's): the presets, less the
     * other one's (they'd both happen); one set in the remap shown by name.
     */
    private fun showMenuButton() {
        if (!::remap.isInitialized) return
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

    private fun showBackAndPrompts() {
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

    private val listenOverlay by lazy { ListenOverlay(this) }

    /** The dropdowns made (showDropdown), to know when one's list is open. */
    private val dropdowns = java.util.Collections.newSetFromMap(java.util.WeakHashMap<MaterialAutoCompleteTextView, Boolean>())

    /** A dropdown's choices, for the cursor (showChooser): over the page, under the cursor. */
    private var chooser: View? = null

    private fun closeChooser() {
        chooser?.let { (it.parent as? ViewGroup)?.removeView(it) }
        chooser = null
    }

    /**
     * [view]'s choices as a list in the launcher's own window, under the
     * field (above it if there is no room): the cursor taps them as any
     * button. A tap outside, or B, closes it.
     */
    @Suppress("UNCHECKED_CAST")
    private fun showChooser(view: MaterialAutoCompleteTextView) {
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
                setColor(themeColor(this@LauncherActivity, R.attr.lc_field))
                setStroke((1 * dp).toInt().coerceAtLeast(1), themeColor(this@LauncherActivity, R.attr.lc_panel_text_dim))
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
    private fun openDropdown(): MaterialAutoCompleteTextView? =
        dropdowns.firstOrNull { it.isPopupShowing } ?: findOpenDropdown(window.decorView)

    /** Any dropdown of the page's (not made by showDropdown: Language, Theme) with its list open. */
    private fun findOpenDropdown(v: View): MaterialAutoCompleteTextView? {
        if (v is MaterialAutoCompleteTextView) return v.takeIf { it.isPopupShowing }
        if (v is ViewGroup) for (i in 0 until v.childCount) findOpenDropdown(v.getChildAt(i))?.let { return it }
        return null
    }

    /**
     * The controller in an open dropdown's list, as focus moves (the
     * cursor hidden): the D-pad and left stick go through its items, A
     * picks one, B closes it. Returns whether the key was its.
     */
    private fun padInDropdown(view: MaterialAutoCompleteTextView, event: KeyEvent): Boolean {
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

    /** The controller's cursor in the menu (MenuNav.kt), in the look chosen. */
    private var nav: CursorNav? = null
    /** The game's cursor picture, once read (null: not extracted yet). */
    private var cursorArt: android.graphics.Bitmap? = null

    private fun setUpNav() {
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

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_DOWN) nav?.onTouch()
        return super.dispatchTouchEvent(event)
    }

    private fun setUpControls() {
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
    private fun showButtonNames() {
        val style = PadStyle.of(config)
        val short = style.short(this)
        findViewById<PadTestView>(R.id.pad_test).apply {
            labels = short
            this.style = style
            invalidate()
        }
        // Turbo ticks: A B X Y LB RB, PadState's first six.
        turboChips.forEachIndexed { i, (id, _) -> findViewById<CompoundButton>(id).text = short[i] }
        if (::remap.isInitialized) remap.setStyle(style)
        showMenuButton()
        if (::setup.isInitialized) setup.setStyle(style)
    }

    private fun showVibration(value: Int) {
        findViewById<TextView>(R.id.vibration_value).text =
            if (value == 0) getString(R.string.off) else getString(R.string.vibration_value, value)
        findViewById<Button>(R.id.vibration_test).isEnabled = value > 0
    }

    private fun showDeadzones() {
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

    private fun refreshPad() {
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

    /** Controls › Test's dialog shown: it has the controller. */
    private var padTestShown = false

    private fun showPadTest(show: Boolean) {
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

    /**
     * The test takes the controller: from its opening until B is held for a
     * second, which gives the cursor back with the dialog left open (to
     * Close it, or set its sliders); a tap on the controller's drawing
     * takes it again.
     */
    private var padTestHeld = false

    // The dialog itself, whatever the section (it can outlive Test being the one shown).
    private fun testing() = padTestShown && padTestHeld

    // The controller goes to the test view (and is kept from moving the
    // focus or going Back while it shows).
    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (section == Section.SETUP && setup.onMotion(event)) return true
        if (pad.onMotion(event) && (testing() || remap.onPad())) {
            findViewById<PadTestView>(R.id.pad_test).invalidate()
            return true
        }
        if (event.source and android.view.InputDevice.SOURCE_JOYSTICK == android.view.InputDevice.SOURCE_JOYSTICK &&
            !setup.isListening && !remap.onPad()) padSteps()
        if (openDropdown() == null && nav?.onMotion(event, pad) == true) return true
        return super.dispatchGenericMotionEvent(event)
    }

    /** B held in Controls › Test or Setup left them: its events until it is up. */
    private var heldBackLeft = false

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        // The cursor's dropdown list (showChooser): B closes it.
        if (chooser != null && (event.keyCode == KeyEvent.KEYCODE_BUTTON_B || event.keyCode == KeyEvent.KEYCODE_BACK)) {
            if (event.action == KeyEvent.ACTION_UP) closeChooser()
            return true
        }
        // Test and Setup take every button: B held for a second leaves them
        // (back to the Controls list, which the controller navigates).
        if (event.keyCode == KeyEvent.KEYCODE_BUTTON_B) {
            if (heldBackLeft) {
                if (event.action == KeyEvent.ACTION_UP) heldBackLeft = false
                return true
            }
            if ((testing() || (section == Section.SETUP && setup.isListening)) && event.action == KeyEvent.ACTION_DOWN &&
                event.eventTime - event.downTime >= 1000) {
                heldBackLeft = true
                pad.onKey(KeyEvent.changeAction(event, KeyEvent.ACTION_UP))  // not held in the test
                if (testing()) {
                    padTestHeld = false  // the dialog stays; the cursor's again
                    findViewById<PadTestView>(R.id.pad_test).invalidate()
                    return true
                }
                setup.pause()  // listening stops; the section stays, for the cursor
                return true
            }
        }
        // Controller setup listening: every key of the controller is its.
        if (section == Section.SETUP && setup.onKey(event)) return true
        // Guide is always handled here: left unhandled, Android turns it into
        // its fallback key (Home on some phones). In the in-game menu, when
        // Guide alone opens the menu, it closes it too.
        if (event.keyCode == KeyEvent.KEYCODE_BUTTON_MODE) {
            pad.onKey(event)
            if (remap.onPad()) return true
            if (testing()) {
                findViewById<PadTestView>(R.id.pad_test).invalidate()
                return true
            }
            if (inGame && event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0 &&
                PadState.menuButtons(config) == 1 shl PadState.GUIDE) {
                resume()
            }
            return true
        }
        // The test open: every controller key is the test's (B held above
        // closes it), never Back or the cursor, even one SdlPad doesn't name.
        if (testing() && (KeyEvent.isGamepadButton(event.keyCode) ||
                event.source and android.view.InputDevice.SOURCE_GAMEPAD == android.view.InputDevice.SOURCE_GAMEPAD ||
                event.source and android.view.InputDevice.SOURCE_JOYSTICK == android.view.InputDevice.SOURCE_JOYSTICK)) {
            if (pad.device == null) refreshPad()
            pad.onKey(event)
            findViewById<PadTestView>(R.id.pad_test).invalidate()
            return true
        }
        val wasNamed = pad.device != null
        val padKey = pad.onKey(event)
        if (padKey && remap.onPad()) return true
        if (padKey && testing()) {
            if (!wasNamed) refreshPad()
            findViewById<PadTestView>(R.id.pad_test).invalidate()
            return true
        }
        // Up too, for the next press to be a new one; whichever key the
        // controller's setup reads as LB / RB / LT / RT.
        if (padKey && !setup.isListening) padSteps()
        if (padKey && navigateWithPad(event)) return true
        return super.dispatchKeyEvent(event)
    }

    /**
     * A controller moves through the menu as a D-pad would (Android's focus;
     * A presses, B goes back), plus: LB / RB the previous / next page, Start
     * resumes the game. With nothing focused yet (after touching), the first
     * press focuses Resume, or the page's button.
     */
    private fun navigateWithPad(event: KeyEvent): Boolean {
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

    /** The controller's buttons padSteps last saw. */
    private var stepButtons = 0

    /**
     * As the desktop's: LB / RB the previous / next section of the page
     * (from its list: the first), stopping at its first and last; LT / RT
     * the previous / next page (as the menu lists them), stopping at the
     * first and last, on its first section. From [pad]'s buttons, newly
     * down: the triggers as keys or as axes (most controllers), after the
     * controller's setup.
     */
    private fun padSteps() {
        val now = pad.buttons
        val pressed = now and stepButtons.inv()
        stepButtons = now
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
     * The sections L1 / R1 step through: all the page's (Test and Setup
     * too: they take the controller only in the test's dialog and while
     * listening for a control).
     */
    private fun padSections(p: Page) = p.sections.filter {
        (it != Section.GPU || GpuDrivers.supported) && it.enabled
    }

    // --- Settings --------------------------------------------------------------

    /**
     * This screen's width / height (landscape). Wider than the game's 16:9
     * (most phones): Fit fills the height (bars on the sides) and Fill the
     * width (crops the top and bottom); narrower (tablets): the other way.
     */
    private fun screenRatio(): Float {
        // maximumWindowMetrics is Android 11+ (minSdk 29: Android 10 throws).
        val (sw, sh) = if (Build.VERSION.SDK_INT >= 30) {
            windowManager.maximumWindowMetrics.bounds.let { it.width() to it.height() }
        } else {
            val m = android.util.DisplayMetrics()
            @Suppress("DEPRECATION")
            windowManager.defaultDisplay.getRealMetrics(m)
            m.widthPixels to m.heightPixels
        }
        return maxOf(sw, sh).toFloat() / maxOf(1, minOf(sw, sh))
    }

    private fun screenIsWide() = screenRatio() >= 16f / 9f

    private fun aspectName(key: String): Int {
        val wide = screenIsWide()
        return when (key) {
            "fill" -> if (wide) R.string.aspect_fit_width else R.string.aspect_fit_height
            "stretch" -> R.string.aspect_stretch_short
            "widescreen" -> R.string.aspect_widescreen_short
            else -> if (wide) R.string.aspect_fit_height else R.string.aspect_fit_width
        }
    }

    private fun languageName() = config.int("language", 1).let { id ->
        languages.firstOrNull { it.first == id }?.second?.first ?: "English"
    }

    // The fan translation's credit under the language (Settings › System).
    private fun showLanguageCredit() {
        val credit = Translation.of(config.int("language", 1))?.credit ?: 0
        findViewById<TextView>(R.id.language_credit).apply {
            isVisible = credit != 0
            if (credit != 0) setText(credit)
        }
    }

    private fun setUpSettings() {
        val language = findViewById<MaterialAutoCompleteTextView>(R.id.language)
        // An adapter that never filters: AutoCompleteTextView filters its list by
        // the text it shows (restored on recreate), which left only "English".
        val names = languages.map { it.second.first }
        language.setDropDownBackgroundDrawable(
            android.graphics.drawable.ColorDrawable(themeColor(this, R.attr.lc_field)),
        )
        language.setAdapter(choiceAdapter(names))
        language.setOnItemClickListener { _, _, position, _ ->
            config["language"] = languages[position].first.toString()
            config.save()
            applyLanguage()
            showLanguageCredit()
        }
        showLanguageCredit()
        // The theme: AppCompat recreates the launcher in the new colours.
        findViewById<MaterialAutoCompleteTextView>(R.id.theme).apply {
            setDropDownBackgroundDrawable(
                android.graphics.drawable.ColorDrawable(themeColor(this@LauncherActivity, R.attr.lc_field)),
            )
            setAdapter(choiceAdapter(LauncherThemes.ALL.map { getString(it.name) }))
            setText(getString(launcherTheme.name), false)
            setOnItemClickListener { _, _, position, _ ->
                val picked = LauncherThemes.ALL[position]
                if (picked == launcherTheme) return@setOnItemClickListener
                config["theme"] = picked.id
                config.save()
                // Opened again in its colours (and layout), on this page.
                themeChanging = true
                recreate()
            }
        }
        // The drawer layout's (Parchment's) choice: the menu up at the launcher's start.
        findViewById<CompoundButton>(R.id.menu_at_start).apply {
            isVisible = !launcherTheme.split
            isChecked = menuAtStart()
            setOnCheckedChangeListener { _, on ->
                config["menu_at_start"] = if (on) "1" else "0"
                config.save()
            }
        }

        findViewById<Button>(R.id.gpu_driver_choose).setOnClickListener { chooseDriver() }
        findViewById<Button>(R.id.backup_export).setOnClickListener {
            when {
                BackupService.status.state == JobState.RUNNING -> BackupService.stop(this)
                // Always a .zip, the settings alone too (Import still takes an older version's .cfg).
                else -> exportBackupTo.launch("asura_wrath_backup.zip")
            }
        }
        findViewById<Button>(R.id.backup_import).setOnClickListener {
            importSettingsFrom.launch(arrayOf("*/*"))
        }
        setupEnv()
        findViewById<Button>(R.id.gpu_driver_install).setOnClickListener {
            pickDriver.launch(arrayOf("application/zip", "application/octet-stream", "*/*"))
        }
        // The width's % (both axes' unless Separate width and height), the
        // height's, and the switch: as the desktop launcher's sliders, moving
        // one drops a size typed there (render_size).
        findViewById<Slider>(R.id.render_scale).addOnChangeListener { _, value, fromUser ->
            if (fromUser && !binding) {
                config["render_scale"] = value.toInt().toString()
                config.remove("render_size")
                save()
            }
        }
        findViewById<Slider>(R.id.render_scale_y).addOnChangeListener { _, value, fromUser ->
            if (fromUser && !binding) {
                config["render_scale_y"] = value.toInt().toString()
                config.remove("render_size")
                save()
            }
        }
        findViewById<MaterialSwitch>(R.id.render_scale_separate).setOnCheckedChangeListener { _, checked ->
            if (!binding) {
                config["render_scale_y"] = if (checked) renderPercentX().toString() else "0"
                config.remove("render_size")
                save()
            }
        }
        // Integer scaling: the upscaler and Sharp HUD go unused with it.
        findViewById<MaterialSwitch>(R.id.integer_scaling).setOnCheckedChangeListener { _, checked ->
            if (!binding) {
                config.setBool("integer_scaling", checked)
                save()
                showRenderScale()
            }
        }
        findViewById<Slider>(R.id.sharpness).addOnChangeListener { _, value, fromUser ->
            showSharpness(value.toInt())
            if (fromUser && !binding) {
                config["sharpness"] = value.toInt().toString()
                save()
            }
        }
        // Frame rate limit: the slider (its far end is Unlimited), the chips suggest.
        findViewById<Slider>(R.id.fps_cap).addOnChangeListener { _, value, fromUser ->
            val cap = if (value.toInt() >= FPS_UNLIMITED_SLOT) 0 else value.toInt()
            showFpsCap(cap)
            for ((id, v) in fpsChips) findViewById<Chip>(id).isChecked = v == cap
            if (fromUser && !binding) {
                config["fps_cap"] = cap.toString()
                save()
            }
        }
        // FPS corner, graphics quality, pop-up position, texture
        // resolution: dropdowns (showSettingDropdowns).
        findViewById<Slider>(R.id.toast_size).addOnChangeListener { _, value, fromUser ->
            showToastSize(value.toInt())
            if (fromUser && !binding) {
                config["toast_size"] = value.toInt().toString()
                save()
            }
        }
        findViewById<Slider>(R.id.toast_seconds).addOnChangeListener { _, value, fromUser ->
            showToastSeconds(value)
            if (fromUser && !binding) {
                config["toast_seconds"] = String.format(Locale.ROOT, "%.1f", value)
                save()
            }
        }
        // In game: the game shows one when it comes back (asura_wrath_app.h OnMenuClosed).
        findViewById<Button>(R.id.toast_example).setOnClickListener {
            File(folders.root, ".toast_example").writeText("1\n")
            resume()
        }
        findViewById<Slider>(R.id.screen_padding).addOnChangeListener { _, value, fromUser ->
            showScreenPadding(value.toInt())
            if (fromUser && !binding) {
                config["screen_padding"] = value.toInt().toString()
                save()
            }
        }
        // Field of view and camera shake (game/camera.h): percent of the game's, in game too.
        findViewById<Slider>(R.id.fov).addOnChangeListener { _, value, fromUser ->
            showFov(value.toInt())
            if (fromUser && !binding) {
                config["fov"] = value.toInt().toString()
                save()
            }
        }
        findViewById<Slider>(R.id.camera_shake).addOnChangeListener { _, value, fromUser ->
            showCameraShake(value.toInt())
            if (fromUser && !binding) {
                config["camera_shake"] = value.toInt().toString()
                save()
            }
        }
        // Wide screens: a radio list, each option with its ⓘ (tap: the tooltip).
        for ((key, ids) in aspectRows) {
            findViewById<RadioButton>(ids.first).setOnClickListener {
                config["aspect"] = key
                save()
            }
            findViewById<View>(ids.second).apply {
                TooltipCompat.setTooltipText(this, contentDescription)
                setOnClickListener { performLongClick() }
            }
        }
        for ((id, name) in turboChips) {
            findViewById<CompoundButton>(id).setOnCheckedChangeListener { _, checked ->
                if (binding) return@setOnCheckedChangeListener
                val set = turboSet().toMutableSet()
                if (checked) set.add(name) else set.remove(name)
                // In PadState.NAMES order, as the native launcher writes it.
                config["turbo"] = PadState.NAMES.filter { it in set }.joinToString(",")
                save()
            }
        }
        for ((id, key) in switches) {
            findViewById<MaterialSwitch>(id).setOnCheckedChangeListener { _, checked ->
                if (!binding) {
                    config.setBool(key, checked)
                    save()
                }
            }
        }
        // This screen's shape, for Wide screens: the names and tooltips follow it.
        val ratio = screenRatio()
        findViewById<TextView>(R.id.aspect_screen).text =
            getString(R.string.aspect_screen, String.format(Locale.ROOT, "%.2f", ratio))
        val wide = ratio >= 16f / 9f
        findViewById<RadioButton>(R.id.aspect_fit).setText(aspectName("fit"))
        findViewById<RadioButton>(R.id.aspect_fill).setText(aspectName("fill"))
        for ((id, text) in listOf(R.id.aspect_fit_info to (if (wide) R.string.aspect_fit else R.string.aspect_fit_tall),
                                  R.id.aspect_fill_info to (if (wide) R.string.aspect_fill else R.string.aspect_fill_tall))) {
            findViewById<View>(id).apply {
                contentDescription = getString(text)
                TooltipCompat.setTooltipText(this, contentDescription)
            }
        }
    }

    // Switch -> launcher.cfg key, and the native launcher's default.
    private val switches = listOf(
        R.id.show_fps to "show_fps", R.id.skip_intro to "skip_intro", R.id.dlc_shaders to "dlc_shaders",
        R.id.no_letterbox to "no_letterbox", R.id.smooth_cutscenes to "smooth_cutscenes", R.id.native_hud to "native_hud", R.id.msaa to "msaa", R.id.fxaa to "fxaa", R.id.no_compression to "no_compression", R.id.native_video to "native_video",
        R.id.toasts to "toasts", R.id.detailed_logs to "detailed_logs", R.id.report_detailed_logs to "detailed_logs", R.id.log_files to "log_files", R.id.trace_picture to "trace_picture",
        // Effects (src/game/graphics_effects.h kGraphicsEffects: the same keys).
        R.id.fx_bloom to "fx_bloom", R.id.fx_depth_of_field to "fx_depth_of_field",
        R.id.fx_motion_blur to "fx_motion_blur", R.id.fx_radial_blur to "fx_radial_blur",
        R.id.fx_ambient_occlusion to "fx_ambient_occlusion",
        R.id.fx_light_shafts to "fx_light_shafts", R.id.fx_lens_flares to "fx_lens_flares",
        R.id.fx_distortion to "fx_distortion",
        // Touch controls (TouchControlsView).
        R.id.touch_show to "touch_show", R.id.touch_hide_with_pad to "touch_hide_with_pad",
        R.id.skip_launcher to "skip_launcher",
    )
    // Turbo chips -> PadState.NAMES (launcher.cfg turbo=a,b,...).
    private val turboChips = listOf(
        R.id.turbo_a to "a", R.id.turbo_b to "b", R.id.turbo_x to "x",
        R.id.turbo_y to "y", R.id.turbo_lb to "lb", R.id.turbo_rb to "rb",
    )
    private fun turboSet(): Set<String> =
        (config["turbo"] ?: "").split(',').map { it.trim().lowercase() }.filter { it.isNotEmpty() }.toSet()
    private val switchDefaults = mapOf(
        "show_fps" to false, "skip_intro" to false, "no_letterbox" to false, "smooth_cutscenes" to true, "native_video" to true, "native_hud" to true, "msaa" to true, "fxaa" to false, "no_compression" to false, "dlc_shaders" to false, "toasts" to true, "detailed_logs" to false, "log_files" to true, "trace_picture" to true,
        "fx_bloom" to true, "fx_depth_of_field" to true, "fx_motion_blur" to true, "fx_radial_blur" to true,
        "fx_ambient_occlusion" to true, "fx_light_shafts" to true, "fx_lens_flares" to true,
        "fx_distortion" to true, "touch_show" to true, "touch_hide_with_pad" to true,
        "skip_launcher" to false,
    )

    /** The Touch layout line: as it comes, or how many are moved or resized. */
    /** Skin: Kenney's for the family (the default), either family's, then the player's; its art below. */
    private fun showTouchSkin() {
        val installed = TouchSkins.installed(this)
        val chosen = config["touch_skin"].orEmpty().takeIf { id ->
            id == TouchSkins.KENNEY_XBOX || id == TouchSkins.KENNEY_PLAYSTATION || installed.any { it.id == id }
        } ?: TouchSkins.AUTO
        fun pick(id: String) {
            if (id == TouchSkins.AUTO) config.remove("touch_skin") else config["touch_skin"] = id
            save()
        }
        val choices = ArrayList<Pair<String, String>>()
        choices += TouchSkins.AUTO to getString(R.string.touch_skin_auto)
        for (style in listOf(PadStyle.XboxPadStyle, PadStyle.PlayStationPadStyle)) {
            KenneyTouchSkin(style).let { choices += it.id to it.name(this) }
        }
        for (skin in installed) choices += skin.id to skin.name(this)
        showDropdown(R.id.touch_skin_select, choices.map { (id, name) -> name to { pick(id) } },
            choices.first { it.first == chosen }.second)
        findViewById<View>(R.id.touch_skin_delete).isVisible = chosen.startsWith(TouchSkins.CUSTOM_PREFIX)
        // Its art (decoded again only when the skin changed).
        val preview = findViewById<LinearLayout>(R.id.touch_skin_preview)
        val key = chosen + "|" + PadStyle.of(config).title
        if (preview.tag != key) {
            preview.tag = key
            preview.removeAllViews()
            val skin = TouchSkins.of(this, config)
            val size = (40 * resources.displayMetrics.density).toInt()
            for (control in TouchSkins.CONTROLS) {
                val art = skin.bitmap(this, control) ?: continue
                preview.addView(ImageView(this).apply {
                    setImageBitmap(art)
                    scaleType = ImageView.ScaleType.FIT_CENTER
                    contentDescription = control
                }, LinearLayout.LayoutParams(size, size).apply { marginEnd = size / 5 })
            }
        }
    }

    private fun importTouchSkin(uri: Uri) {
        val name = runCatching { displayName(uri) }.getOrNull()
        Thread {
            val result = try {
                Result.success(TouchSkins.import(this, uri, name))
            } catch (e: TouchSkins.ImportError) {
                Result.failure(e)
            } catch (e: Exception) {
                Result.failure(TouchSkins.ImportError(R.string.touch_skin_unreadable))
            }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                result.onSuccess { skin ->
                    config["touch_skin"] = skin.id
                    save()
                    toast(getString(R.string.touch_skin_added, skin.name(this), skin.controls().size, TouchSkins.CONTROLS.size))
                }.onFailure { e ->
                    toast(getString((e as? TouchSkins.ImportError)?.reason ?: R.string.touch_skin_unreadable))
                }
            }
        }.start()
    }

    private fun touchLayoutSummary(): String {
        val n = (config["touch_layout"] ?: "").split(';').count { it.isNotBlank() }
        return if (n == 0) getString(R.string.touch_layout_default)
        else resources.getQuantityString(R.plurals.touch_layout_changed, n, n)
    }

    /** The Touch controls line: off, always, or hidden with a controller. */
    private fun touchSummary() = getString(when {
        !config.bool("touch_show", true) -> R.string.touch_off
        !config.bool("touch_hide_with_pad", true) -> R.string.touch_on
        else -> R.string.touch_auto
    })

    // Settings › Graphics quality levels (src/game/graphics_effects.h
    // kGraphicsQualities: the same keys and levels; "high" is the game's).
    private val qualities = listOf(
        "textures" to listOf("low", "medium", "high"),
        "filtering" to listOf("low", "medium", "high", "ultra"),
        "models" to listOf("low", "medium", "high"),
        "draw_distance" to listOf("low", "medium", "high", "ultra"),
        "shadows" to listOf("off", "low", "medium", "high", "ultra"),
    )
    private val qualitySelects = mapOf(
        "textures" to R.id.quality_textures_select, "filtering" to R.id.quality_filtering_select,
        "models" to R.id.quality_models_select, "draw_distance" to R.id.quality_draw_distance_select,
        "shadows" to R.id.quality_shadows_select,
    )
    private fun qualityName(level: String) = getString(when (level) {
        "off" -> R.string.quality_off; "low" -> R.string.quality_low; "medium" -> R.string.quality_medium
        "ultra" -> R.string.quality_ultra; else -> R.string.quality_high
    })
    private fun quality(c: LauncherConfig, key: String) =
        c["quality_$key"]?.takeIf { it in QUALITY_LEVELS }
            // Dynamic shadows was an effect before Shadow quality had Off.
            ?: if (key == "shadows" && !c.bool("fx_shadows", true)) "off" else "high"

    /** The Graphics line: how many settings and effects differ from the game's. */
    private fun graphicsSummary(): String {
        val changed = qualities.count { (key, _) -> quality(config, key) != "high" } +
            switches.count { (_, key) -> key.startsWith("fx_") && !config.bool(key, true) }
        return if (changed == 0) getString(R.string.graphics_default)
        else resources.getQuantityString(R.plurals.graphics_changed, changed, changed)
    }
    private val textureResolutions = listOf("auto", "full", "half", "quarter", "eighth")
    private fun textureResolutionName(key: String) = when (key) {
        "auto" -> getString(R.string.texture_resolution_auto)
        "full" -> getString(R.string.texture_resolution_full)
        "half" -> "1/2"; "quarter" -> "1/4"; else -> "1/8"
    }

    private val fpsChips = listOf(R.id.fps_30 to 30, R.id.fps_60 to 60, R.id.fps_120 to 120, R.id.fps_unlimited to 0)

    /** Settings' dropdowns, from launcher.cfg (refresh). */
    private fun showSettingDropdowns() {
        fun set(key: String, value: String) {
            config[key] = value
            save()
        }
        // FPS: the slider's suggestions (none checked when the cap is none of them).
        val cap = config.int("fps_cap", 30).coerceIn(0, 999)
        for ((id, value) in fpsChips) findViewById<Chip>(id).apply {
            isChecked = value == cap
            setOnClickListener { set("fps_cap", value.toString()); refresh() }
        }
        // Its corner: top left, top right, bottom left, bottom right (the pop-ups' names).
        val corners = listOf(R.string.toast_pos_0, R.string.toast_pos_2, R.string.toast_pos_5, R.string.toast_pos_7).map(::getString)
        showDropdown(R.id.fps_corner_select,
            corners.mapIndexed { i, name -> name to { set("fps_corner", i.toString()) } },
            corners[config.int("fps_corner", 0).coerceIn(0, 3)])
        // The preset: every level at once, each kept in its setting's range, and
        // the effects it turns off (as graphics_effects.h kGraphicsPresets);
        // Custom when the settings match none. Very low: the lowest levels.
        fun presetLevel(levels: List<String>, preset: String) = when {
            preset in levels -> preset
            QUALITY_LEVELS.indexOf(preset) > QUALITY_LEVELS.indexOf(levels.last()) -> levels.last()
            else -> levels.first()
        }
        val presets = listOf("ultra", "high", "medium", "low", "off")
        val effectsOff = mapOf(
            "medium" to setOf("fx_motion_blur", "fx_ambient_occlusion"),
            "low" to setOf("fx_motion_blur", "fx_ambient_occlusion", "fx_depth_of_field",
                "fx_light_shafts", "fx_lens_flares"),
        )
        val effects = switches.map { it.second }.filter { it.startsWith("fx_") }
        fun effectOn(preset: String, key: String) =
            preset != "off" && key !in effectsOff[preset].orEmpty()
        fun presetName(p: String) = if (p == "off") getString(R.string.quality_very_low) else qualityName(p)
        val preset = presets.firstOrNull { p ->
            qualities.all { (key, levels) -> quality(config, key) == presetLevel(levels, p) } &&
                effects.all { config.bool(it, true) == effectOn(p, it) }
        }
        showDropdown(R.id.graphics_preset_select, presets.map { p ->
            presetName(p) to {
                for ((key, levels) in qualities) config["quality_$key"] = presetLevel(levels, p)
                for (key in effects) config.setBool(key, effectOn(p, key))
                config.remove("fx_shadows")
                save()
            }
        } + listOfNotNull((getString(R.string.quality_custom) to {}).takeIf { preset == null }),
            preset?.let(::presetName) ?: getString(R.string.quality_custom))
        for ((key, levels) in qualities) {
            val current = quality(config, key).takeIf { it in levels } ?: "high"
            showDropdown(qualitySelects.getValue(key), levels.map { level ->
                qualityName(level) to {
                    config["quality_$key"] = level
                    if (key == "shadows") config.remove("fx_shadows")
                    save()
                }
            }, qualityName(current))
        }
        // Achievement pop-ups (game_toast.h ToastOptions); as launcher.cpp:
        // toast_position, or the older toast_corner.
        val positions = (0 until 8).map { getString(toastPositionName(it)) }
        val toastPosition = config.int("toast_position", -1).takeIf { it in 0..7 }
            ?: intArrayOf(0, 2, 5, 7)[config.int("toast_corner", 3).coerceIn(0, 3)]
        showDropdown(R.id.toast_position_select,
            positions.mapIndexed { i, name -> name to { set("toast_position", i.toString()) } }, positions[toastPosition])
        // Upscaler and sharpening (below 100%; as launcher.cpp kUpscalers).
        val upscaler = config["upscaler"]?.let { if (it == "lanczos") "bicubic" else it }?.takeIf { it in upscalers } ?: "bilinear"
        showDropdown(R.id.upscaler_select,
            upscalers.map { k -> upscalerName(k) to { set("upscaler", k) } }, upscalerName(upscaler))
        // Sharpening: RCAS after FSR 1, or NIS's own.
        findViewById<View>(R.id.sharpness_group).visibility =
            if (upscaler == "fsr1" || upscaler == "nis") View.VISIBLE else View.GONE
        findViewById<TextView>(R.id.sharpening_hint).setText(
            if (upscaler == "nis") R.string.sharpening_hint_nis else R.string.sharpening_hint)
        val sharpness = config.int("sharpness", 0).coerceIn(0, 100) / 5 * 5
        findViewById<Slider>(R.id.sharpness).value = sharpness.toFloat()
        showSharpness(sharpness)
        // Texture resolution (read when the game starts).
        val texture = config["texture_resolution"]?.takeIf { it in textureResolutions } ?: "auto"
        showDropdown(R.id.texture_resolution_select,
            textureResolutions.map { k -> textureResolutionName(k) to { set("texture_resolution", k) } },
            textureResolutionName(texture))
    }
    private val aspectRows = mapOf(
        "fit" to (R.id.aspect_fit to R.id.aspect_fit_info),
        "fill" to (R.id.aspect_fill to R.id.aspect_fill_info),
        "stretch" to (R.id.aspect_stretch to R.id.aspect_stretch_info),
        "widescreen" to (R.id.aspect_widescreen to R.id.aspect_widescreen_info),
    )

    private fun toastPositionName(i: Int) = when (i) {
        0 -> R.string.toast_pos_0; 1 -> R.string.toast_pos_1; 2 -> R.string.toast_pos_2; 3 -> R.string.toast_pos_3
        4 -> R.string.toast_pos_4; 5 -> R.string.toast_pos_5; 6 -> R.string.toast_pos_6; else -> R.string.toast_pos_7
    }

    private fun showFov(percent: Int) {
        findViewById<TextView>(R.id.fov_value).text = getString(R.string.percent_value, percent)
    }

    private fun showCameraShake(percent: Int) {
        findViewById<TextView>(R.id.camera_shake_value).text =
            if (percent == 0) getString(R.string.off) else getString(R.string.percent_value, percent)
    }

    private fun showToastSize(percent: Int) {
        findViewById<TextView>(R.id.toast_size_value).text = getString(R.string.percent_value, percent)
    }

    private fun showToastSeconds(seconds: Float) {
        findViewById<TextView>(R.id.toast_seconds_value).text =
            getString(R.string.seconds_value, String.format(Locale.getDefault(), "%.1f", seconds))
    }

    private fun showScreenPadding(dp: Int) {
        findViewById<TextView>(R.id.screen_padding_value).text =
            if (dp == 0) getString(R.string.off) else getString(R.string.screen_padding_value, dp)
    }

    private fun showFpsCap(cap: Int) {
        findViewById<TextView>(R.id.fps_cap_value).text = when (cap) {
            0 -> getString(R.string.fps_unlimited)
            30 -> getString(R.string.fps_value_game, cap)
            else -> getString(R.string.fps_value, cap)
        }
    }

    // Settings › Display › GPU driver (GpuDrivers.kt).
    private fun driverLabel(d: GpuDrivers.Driver) =
        listOf(d.name, d.version).filter { it.isNotEmpty() }.joinToString(" ")

    private fun currentDriverLabel() =
        drivers.find(config["gpu_driver"])?.let(::driverLabel) ?: getString(R.string.gpu_driver_system)

    /** The installed drivers and the phone's own: pick one for the next start, or delete one. */
    private fun chooseDriver() {
        val installed = drivers.list()
        val current = config["gpu_driver"] ?: ""
        val labels = listOf(getString(R.string.gpu_driver_system)) + installed.map { d ->
            driverLabel(d) + (if (d.author.isNotEmpty()) " · " + d.author else "")
        }
        var picked = installed.indexOfFirst { it.id == current } + 1  // 0: the phone's
        dialog()
            .setTitle(R.string.gpu_driver)
            .setSingleChoiceItems(labels.toTypedArray(), picked) { _, which -> picked = which }
            .setPositiveButton(R.string.gpu_driver_use) { _, _ ->
                config["gpu_driver"] = if (picked == 0) "" else installed[picked - 1].id
                save()
            }
            .setNeutralButton(R.string.gpu_driver_delete) { _, _ ->
                val driver = installed.getOrNull(picked - 1) ?: return@setNeutralButton
                confirm(R.string.gpu_driver_delete_title, driverLabel(driver), R.string.gpu_driver_delete) {
                    drivers.delete(driver.id)
                    if (current == driver.id) config["gpu_driver"] = ""
                    save()
                }
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    /** Unpacks a driver .zip (off the UI thread) and picks it. */
    private fun installDriver(uri: Uri) {
        val button = findViewById<Button>(R.id.gpu_driver_install)
        button.isEnabled = false
        Thread {
            val result = runCatching { drivers.install(uri) }
            runOnUiThread {
                button.isEnabled = true
                result.onSuccess { d ->
                    config["gpu_driver"] = d.id
                    save()
                    toast(getString(R.string.gpu_driver_installed, driverLabel(d)))
                }.onFailure { e ->
                    toast(getString(R.string.gpu_driver_install_failed, e.message ?: ""))
                }
            }
        }.start()
    }

    private val upscalers =
        listOf("bilinear", "nearest", "sharp_bilinear", "bicubic", "fsr1", "nis", "sgsr")

    private fun upscalerName(key: String): String = when (key) {
        "nearest" -> getString(R.string.upscaler_nearest)
        "sharp_bilinear" -> getString(R.string.upscaler_sharp_bilinear)
        "bicubic" -> getString(R.string.upscaler_bicubic)
        "fsr1" -> "AMD FSR 1"
        "nis" -> "NVIDIA NIS"
        "sgsr" -> "Snapdragon GSR"
        else -> getString(R.string.upscaler_bilinear)
    }

    private fun showSharpness(percent: Int) {
        findViewById<TextView>(R.id.sharpness_value).text =
            if (percent == 0) getString(R.string.sharpening_off) else "$percent%"
    }

    // launcher.cfg's render resolution, as launcher.cpp reads it: render_scale
    // (the width's %, or both axes'), render_scale_y (the height's, 0 = the
    // width's) and render_size (exact pixels typed in the desktop launcher,
    // 0x0 = none), which wins over the %s.
    private fun renderPercentX() = config.int("render_scale", 100).coerceIn(5, 400)
    private fun renderSeparate() = config.int("render_scale_y", 0) > 0
    private fun renderPercentY() =
        if (renderSeparate()) config.int("render_scale_y", 0).coerceIn(5, 400) else renderPercentX()
    private fun renderPixels(): Pair<Int, Int> {
        val size = config["render_size"]?.trim()?.split('x')?.mapNotNull { it.toIntOrNull() }
        if (size != null && size.size == 2 && size[0] > 0 && size[1] > 0) {
            return size[0].coerceIn(64, 5120) to size[1].coerceIn(36, 2880)
        }
        return (1280 * renderPercentX() + 50) / 100 to (720 * renderPercentY() + 50) / 100
    }
    /** "50%", or "50% × 75%" with the width and height apart (the summary). */
    private fun renderPercentText(): String {
        val (x, y) = renderPercentX() to renderPercentY()
        return if (x == y) "$x%" else "$x% × $y%"
    }

    private fun showRenderScale() {
        val percent = renderPercentX()
        val percentY = renderPercentY()
        val separate = renderSeparate()
        val (width, height) = renderPixels()
        // The upscaler enlarges a smaller picture to 1280x720 and the frame to
        // the screen: greyed out when the frame is already as large as the
        // screen (the game runs landscape, full screen).
        val metrics = resources.displayMetrics
        val long = maxOf(metrics.widthPixels, metrics.heightPixels)
        val short = minOf(metrics.widthPixels, metrics.heightPixels)
        // Integer scaling (launcher.cpp's): whole multiples, no upscaler, and
        // Sharp HUD off (the launcher.cpp side forces MANTRA_NATIVE_HUD=0).
        val integer = config.bool("integer_scaling", false)
        val canEnlarge = !integer &&
            (width < 1280 || height < 720 || long >= width + width / 16 || short >= height + height / 16)
        val group = findViewById<View>(R.id.upscaler_group)
        group.alpha = if (canEnlarge) 1f else 0.5f
        (findViewById<View>(R.id.upscaler_select).parent.parent as? View)?.isEnabled = canEnlarge
        findViewById<View>(R.id.upscaler_select).isEnabled = canEnlarge
        findViewById<View>(R.id.sharpness).isEnabled = canEnlarge
        findViewById<TextView>(R.id.upscaler_hint).setText(when {
            integer -> R.string.upscaler_integer
            canEnlarge -> R.string.upscaler_hint
            else -> R.string.upscaler_nothing
        })
        findViewById<View>(R.id.native_hud).isEnabled = !integer
        findViewById<TextView>(R.id.native_hud_hint).setText(
            if (integer) R.string.native_hud_integer else R.string.native_hud_hint)
        findViewById<View>(R.id.render_scale_y_group).visibility = if (separate) View.VISIBLE else View.GONE
        findViewById<TextView>(R.id.render_scale_value).text = when {
            separate -> getString(R.string.render_resolution_width, percent, width)
            percent == 100 && width == 1280 && height == 720 -> getString(R.string.render_resolution_game, percent, width, height)
            else -> getString(R.string.render_resolution_value, percent, width, height)
        }
        findViewById<TextView>(R.id.render_scale_y_value).text =
            getString(R.string.render_resolution_height, percentY, height)
    }

    // --- About -----------------------------------------------------------------

    private fun setUpAbout() {
        // Game data › Shaders: the latest release, with the shader cache to download.
        findViewById<TextView>(R.id.shaders_releases).apply {
            paint.isUnderlineText = true
            setOnClickListener {
                runCatching {
                    startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(BuildConfig.REPOSITORY_URL + "/releases/latest")))
                }
            }
        }
        findViewById<TextView>(R.id.about_repository).apply {
            text = BuildConfig.REPOSITORY_URL
            paint.isUnderlineText = true
            setOnClickListener {
                runCatching { startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(BuildConfig.REPOSITORY_URL))) }
            }
        }
        val build = findViewById<LinearLayout>(R.id.about_build)
        build.addView(labelled(getString(R.string.about_version_label),
            BuildConfig.GIT_VERSION.ifEmpty { BuildConfig.VERSION_NAME }))
        build.addView(labelled(getString(R.string.about_built), BuildConfig.BUILD_DATE))
        build.addView(labelled(getString(R.string.about_shader_format), BuildConfig.SHADER_CACHE_VERSION.toString()))
        val device = findViewById<LinearLayout>(R.id.about_device)
        for (row in DeviceInfo.rows(this)) device.addView(labelled(getString(row.label), row.value))
        LauncherArt.applyFonts(build)
        LauncherArt.applyFonts(device)
        findViewById<Button>(R.id.about_copy).setOnClickListener {
            val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
            clipboard.setPrimaryClip(ClipData.newPlainText(getString(R.string.app_name), DeviceInfo.copyText(this)))
            findViewById<TextView>(R.id.about_copy_note).setText(R.string.about_copied)
        }
    }

    // --- State -> views --------------------------------------------------------

    private fun save() {
        config.save()
        refresh()
    }

    private fun refresh() {
        binding = true
        try {
            refreshGame()
            refreshShaders()
            refreshFiles()

            findViewById<MaterialAutoCompleteTextView>(R.id.language).setText(languageName(), false)
            // The sliders step 5%: a typed size's % shows rounded.
            findViewById<Slider>(R.id.render_scale).value = ((renderPercentX() + 2) / 5 * 5).coerceIn(5, 400).toFloat()
            findViewById<Slider>(R.id.render_scale_y).value = ((renderPercentY() + 2) / 5 * 5).coerceIn(5, 400).toFloat()
            findViewById<MaterialSwitch>(R.id.render_scale_separate).isChecked = renderSeparate()
            findViewById<MaterialSwitch>(R.id.integer_scaling).isChecked = config.bool("integer_scaling", false)
            showRenderScale()
            findViewById<TextView>(R.id.gpu_driver_value).text = currentDriverLabel()
            showBackAndPrompts()
            showButtonNames()
            val vibration = config.int("vibration", 100).coerceIn(0, 200) / 10 * 10
            findViewById<Slider>(R.id.vibration).value = vibration.toFloat()
            showVibration(vibration)
            findViewById<Slider>(R.id.deadzone_left).value = percent(config.double("deadzone_left")).coerceIn(0, 50).toFloat()
            findViewById<Slider>(R.id.deadzone_right).value = percent(config.double("deadzone_right")).coerceIn(0, 50).toFloat()
            showDeadzones()
            val cap = config.int("fps_cap", 30).coerceIn(0, 999)
            findViewById<Slider>(R.id.fps_cap).value =
                if (cap == 0) FPS_UNLIMITED_SLOT.toFloat() else cap.coerceAtLeast(15).toFloat()
            showFpsCap(cap)
            showSettingDropdowns()
            findViewById<View>(R.id.fps_corner).isVisible = config.bool("show_fps", false)
            findViewById<TextView>(R.id.touch_layout_state).text = touchLayoutSummary()
            showTouchSkin()
            findViewById<View>(R.id.touch_layout_default).isEnabled =
                TouchControlsView.LAYOUT_KEYS.any { !config[it].isNullOrEmpty() }
            remap.show()
            val touchShown = config.bool("touch_show", true)
            findViewById<View>(R.id.touch_hide_with_pad).isEnabled = touchShown
            // With the controller's name: what hides them, if it isn't one.
            findViewById<TextView>(R.id.touch_status).text = PadState.connectedPad()?.let {
                getString(R.string.touch_status_pad) + " (" + it.name + ")"
            } ?: getString(R.string.touch_status_none)
            findViewById<View>(R.id.touch_options).alpha = if (touchShown) 1f else 0.5f
            val padding = config.int("screen_padding", 0).coerceIn(0, 64) / 4 * 4
            // 140% on phones.
            val toastSize = (config.int("toast_size", 140) + 5) / 10 * 10
            findViewById<Slider>(R.id.toast_size).value = toastSize.coerceIn(50, 250).toFloat()
            showToastSize(toastSize.coerceIn(50, 250))
            val toastSeconds = ((config["toast_seconds"]?.toFloatOrNull() ?: 4.5f) * 2).roundToInt() / 2f
            findViewById<Slider>(R.id.toast_seconds).value = toastSeconds.coerceIn(1f, 15f)
            showToastSeconds(toastSeconds.coerceIn(1f, 15f))
            val toastsOn = config.bool("toasts", true)
            findViewById<View>(R.id.toast_options).alpha = if (toastsOn) 1f else 0.5f
            findViewById<Button>(R.id.toast_example).isEnabled = inGame
            findViewById<TextView>(R.id.toast_example_hint).isVisible = !inGame
            findViewById<Slider>(R.id.screen_padding).value = padding.toFloat()
            showScreenPadding(padding)
            val aspect = config["aspect"]?.takeIf { it in aspectRows } ?: "widescreen"
            for ((key, ids) in aspectRows) findViewById<RadioButton>(ids.first).isChecked = key == aspect
            findViewById<View>(R.id.widescreen_options).isVisible = aspect == "widescreen"
            // As launcher.cpp kHudAreas; 16:9 when unset.
            val hudAreas = listOf("auto", "4:3", "16:9", "16:10", "21:9", "32:9")
            fun hudAreaName(key: String) = if (key == "auto") getString(R.string.hud_area_window) else key
            val hudArea = config["hud_area"]?.takeIf { it in hudAreas } ?: "16:9"
            showDropdown(R.id.hud_area_select, hudAreas.map { key ->
                hudAreaName(key) to {
                    config["hud_area"] = key
                    save()
                }
            }, hudAreaName(hudArea))
            // As launcher.cpp kMovieSides; black when unset.
            val movieSides = listOf(
                "black" to R.string.movie_sides_black,
                "fill" to (if (screenIsWide()) R.string.movie_sides_fill else R.string.movie_sides_fill_tall),
                "stretch" to R.string.aspect_stretch,
                "blur" to R.string.movie_sides_blur,
            )
            val sides = config["movie_sides"]?.takeIf { s -> movieSides.any { it.first == s } } ?: "blur"
            showDropdown(R.id.movie_sides_select, movieSides.map { (key, name) ->
                getString(name) to {
                    config["movie_sides"] = key
                    save()
                }
            }, getString(movieSides.first { it.first == sides }.second))
            // As launcher.cpp: 50-200 and 0-100, here in steps of 5.
            val fov = (config.int("fov", 100).coerceIn(50, 200) + 2) / 5 * 5
            findViewById<Slider>(R.id.fov).value = fov.toFloat()
            showFov(fov)
            val shake = (config.int("camera_shake", 100).coerceIn(0, 100) + 2) / 5 * 5
            findViewById<Slider>(R.id.camera_shake).value = shake.toFloat()
            showCameraShake(shake)
            for ((id, key) in switches) {
                findViewById<MaterialSwitch>(id).isChecked = config.bool(key, switchDefaults.getValue(key))
            }
            val turbo = turboSet()
            for ((id, name) in turboChips) findViewById<CompoundButton>(id).isChecked = name in turbo
            val shown = section
            when {
                shown == null -> if (page.sections.isNotEmpty()) showList() else if (page == Page.ACHIEVEMENTS) refreshAchievements()
                shown.refreshOnBind -> shown.refresh(this)
            }
        } finally {
            binding = false
        }
    }

    private fun refreshFiles() {
        findViewById<TextView>(R.id.files_path).text =
            if (filesChosen()) folders.files(config).absolutePath else getString(R.string.game_not_chosen)
        val status = findViewById<TextView>(R.id.files_status)
        status.isVisible = !filesChosen()
        status.text = getString(R.string.files_required)
        status.setTextColor(themeColor(this, R.attr.lc_bad))
        findViewById<Button>(R.id.files_scan).isVisible = filesChosen()
    }

    private fun refreshGame() {
        val game = gameFolder()
        val path = findViewById<TextView>(R.id.game_path)
        val status = findViewById<TextView>(R.id.game_status)
        path.text = game?.absolutePath ?: getString(R.string.game_not_chosen)
        val found = gameFound()
        status.isVisible = game != null
        status.text = getString(if (found) R.string.game_found else R.string.game_missing)
        status.setTextColor(themeColor(this, if (found) R.attr.lc_good else R.attr.lc_bad))
    }

    private fun refreshShaders() {
        showShaderBuild(ShaderBuildService.status)
        showIsoExtract(IsoExtractService.status)
        val cache = folders.shaderCache(config)
        val state = shaderState(cache)
        val status = findViewById<TextView>(R.id.shaders_status)
        status.text = shaderText(state)
        status.setTextColor(themeColor(this, if (state.first == ShaderState.READY) R.attr.lc_good else R.attr.lc_bad))
        findViewById<TextView>(R.id.shaders_path).text = cache.absolutePath
        // As the desktop sidebar: what is missing, above Play (and a dot on
        // the menu button when the sidebar is a drawer). Tapping it goes there.
        val text = when {
            !filesChosen() -> getString(R.string.notice_files)
            !gameFound() -> getString(R.string.notice_game)
            state.first != ShaderState.READY -> getString(R.string.notice_shaders)
            else -> null
        }
        val notice = findViewById<TextView>(R.id.play_notice)
        notice.isVisible = text != null && !inGame
        notice.text = text
        findViewById<View>(R.id.menu_notice).isVisible = text != null && drawer != null && !inGame
    }

    // --- In game (InGameMenuActivity) -------------------------------------------

    /**
     * In game, as the desktop launcher over the running game: the paused game
     * dimmed behind, the page on a plain panel (no parchment image) with the
     * game showing around it, the drawer see-through.
     */
    /**
     * In game, Back first shows only this over the dimmed game: the menu
     * button, Quit, Restart and Resume. A page from the drawer brings the
     * panel; Back from a page's list returns here.
     */
    private var overlay = false

    private fun setOverlay(on: Boolean) {
        overlay = on
        val panel = findViewById<PanelLayout>(R.id.panel)
        panel.setBackgroundColor(if (on) 0 else themeColor(this, R.attr.lc_in_game_panel))
        findViewById<View>(R.id.panel_scroll).visibility = if (on) View.INVISIBLE else View.VISIBLE
        findViewById<View>(R.id.page_title).isVisible = !on
        if (on) {
            findViewById<View>(R.id.crumb_sep).isVisible = false
            findViewById<View>(R.id.section_title).isVisible = false
            for (p in Page.entries) findViewById<MenuButton>(p.menu).current = false
        }
        // Over the dimmed game light, whatever the theme.
        val ink = if (on) getColor(R.color.ink_on_dark) else themeColor(this, R.attr.lc_panel_text)
        ((findViewById<ViewGroup>(R.id.menu_button)).getChildAt(0) as ImageView).imageTintList =
            android.content.res.ColorStateList.valueOf(ink)
        findViewById<Button>(R.id.quit).setTextColor(
            if (on) getColor(R.color.ink_on_dark) else themeColor(this, R.attr.lc_mark))
    }

    private fun overGame() {
        val dp = resources.displayMetrics.density
        findViewById<View>(R.id.drawer).setBackgroundColor(ContextCompat.getColor(this, R.color.in_game_dim))
        findViewById<View>(R.id.sidebar).setBackgroundColor(themeColor(this, R.attr.lc_in_game_sidebar))
        findViewById<PanelLayout>(R.id.panel).apply {
            plain = true
            setBackgroundColor(themeColor(this@LauncherActivity, R.attr.lc_in_game_panel))
            (layoutParams as ViewGroup.MarginLayoutParams).setMargins((16 * dp).toInt(), (12 * dp).toInt(), (16 * dp).toInt(), (12 * dp).toInt())
        }
        hideSystemBars()
    }

    // The bars come back with a dialog or the keyboard: hidden again after.
    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    /**
     * The app's icon on the sidebar's colour, a moment at start. Android's own
     * splash skips the icon when the launch turns the screen (portrait home,
     * landscape launcher): this one shows it whatever the turn.
     */
    private fun showSplash() {
        val content = findViewById<ViewGroup>(android.R.id.content)
        val size = (160 * resources.displayMetrics.density).toInt()
        val splash = FrameLayout(this).apply {
            setBackgroundColor(themeColor(this@LauncherActivity, R.attr.lc_sidebar))
            isClickable = true  // nothing under it taps meanwhile
            addView(ImageView(this@LauncherActivity).apply {
                setImageDrawable(ContextCompat.getDrawable(this@LauncherActivity, R.mipmap.ic_launcher))
                importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            }, FrameLayout.LayoutParams(size, size, Gravity.CENTER))
        }
        content.addView(splash, ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.MATCH_PARENT))
        splash.postDelayed({
            splash.animate().alpha(0f).setDuration(250).withEndAction { content.removeView(splash) }.start()
        }, 700)
    }

    /** In game and before Play: no status or navigation bar, as the game (a swipe shows them). */
    private fun hideSystemBars() {
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        WindowCompat.setDecorFitsSystemWindows(window, false)
        WindowInsetsControllerCompat(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }
    }

    private fun setUpInGame() {
        findViewById<View>(R.id.play).isVisible = false
        findViewById<View>(R.id.debug_run).isVisible = false
        findViewById<View>(R.id.in_game_bar).isVisible = true
        findViewById<View>(R.id.quit).isVisible = true
        findViewById<Button>(R.id.resume).setOnClickListener { resume() }
        findViewById<Button>(R.id.trace).setOnClickListener { traceNextFrame() }
        findViewById<Button>(R.id.restart).setOnClickListener {
            confirm(R.string.restart_title, getString(R.string.progress_lost), R.string.restart) { restartGame() }
        }
        findViewById<Button>(R.id.quit).setOnClickListener {
            confirm(R.string.quit_title, getString(R.string.progress_lost), R.string.quit) { endGame() }
        }
    }

    private fun confirm(title: Int, text: String, yes: Int, action: () -> Unit) {
        dialog()
            .setTitle(title)
            .setMessage(text)
            .setPositiveButton(yes) { _, _ -> action() }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    // As the desktop's NeedsRestart (no_letterbox included), and the game folder and language the
    // game runs with: these apply at the next start.
    private fun restartNeeded(): Boolean {
        val start = GameActivity.startConfig ?: return false
        fun fill(c: LauncherConfig) = c["aspect"] == "fill"
        // Sharp HUD as the game uses it: integer scaling turns it off (it applies live itself).
        fun sharpHud(c: LauncherConfig) = c.bool("native_hud", true) && !c.bool("integer_scaling", false)
        return fill(start) != fill(config) ||
            start.int("language", 1) != config.int("language", 1) ||
            (start["game_data"] ?: "") != (config["game_data"] ?: "") ||
            (start["gpu_driver"] ?: "") != (config["gpu_driver"] ?: "") ||
            start.bool("no_letterbox", false) != config.bool("no_letterbox", false) ||
            start.bool("smooth_cutscenes", true) != config.bool("smooth_cutscenes", true) ||
            start.bool("native_video", true) != config.bool("native_video", true) ||
            sharpHud(start) != sharpHud(config) ||
            start.bool("msaa", true) != config.bool("msaa", true) ||
            start.bool("no_compression", false) != config.bool("no_compression", false) ||
            start.withPrefix(ENV_PREFIX).toMap() != config.withPrefix(ENV_PREFIX).toMap() ||
            switches.any { (_, key) ->
                key.startsWith("fx_") && start.bool(key, true) != config.bool(key, true)
            } ||
            qualities.any { (key, _) -> quality(start, key) != quality(config, key) }
    }

    /** Back to the game (it reloads launcher.cfg: asura_wrath_app.h OnMenuClosed). */
    private fun resume() {
        if (!restartNeeded()) {
            finish()
            return
        }
        dialog()
            .setTitle(R.string.restart_title)
            .setMessage(getString(R.string.restart_needed) + "\n\n" + getString(R.string.progress_lost))
            .setPositiveButton(R.string.restart) { _, _ -> restartGame() }
            .setNegativeButton(R.string.later) { _, _ -> finish() }
            .show()
    }

    // As platform_android.cpp ReplaceProcess: a note for LauncherActivity,
    // which starts the game again once this process ends.
    private fun restartGame() {
        folders.restartRequest.writeText("game\n")
        endGame()
    }

    /**
     * Ends the game's process (this menu's too), back to the launcher. Both
     * activities finish first: Android would otherwise bring the game back
     * (an activity whose process died is recreated when it's on top), and
     * SDL's own finish waits for a game that is paused under this menu.
     */
    private fun endGame() {
        GameActivity.current?.finish()
        finish()
        android.os.Process.killProcess(android.os.Process.myPid())
    }

    // --- Play ------------------------------------------------------------------

    /** Debug (split) or the Debug run box (in game's layout): this Play is a debug run. */
    private var debugRequested = false

    private fun play(debug: Boolean = false) {
        debugRequested = debug
        if (!filesReady()) return
        if (IsoExtractService.status.state == JobState.RUNNING) {
            toast(IsoExtractService.statusText(this, IsoExtractService.status))
            return
        }
        // The game reads the cache at start; the build is still writing it.
        if (ShaderBuildService.status.state == JobState.RUNNING) {
            toast(getString(R.string.shaders_building))
            return
        }
        val game = gameFolder()
        if (game == null || !gameFound()) {
            toast(getString(R.string.game_needed))
            return
        }
        // A folder outside the app's own needs the access the picker asked for.
        if (!game.absolutePath.startsWith(folders.root.absolutePath) && !StorageAccess.granted(this)) {
            choose(pickGame)
            return
        }
        if (config["game_data"].isNullOrEmpty()) {
            config["game_data"] = game.absolutePath
            config.save()
        }
        // Without the cache nothing is drawn (a shader missing from it isn't
        // built in game): build it first, then the game starts by itself.
        val state = shaderState(folders.shaderCache(config)).first
        if (state != ShaderState.READY) {
            dialog()
                .setMessage(R.string.shaders_needed_build)
                .setPositiveButton(R.string.build_and_play) { _, _ ->
                    playAfterBuild = true
                    // An outdated or unknown cache is rebuilt from the start.
                    buildShaders(fresh = state != ShaderState.MISSING)
                    showPage(Page.GAME, Section.SHADERS)
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
            return
        }
        startGame()
    }

    /** Play asked for the shader build: start the game when it's done. */
    private var playAfterBuild = false

    private fun playIfBuilt(status: ShaderBuildService.Status) {
        if (!playAfterBuild || status.state == JobState.RUNNING) return
        playAfterBuild = false
        if (status.state == JobState.DONE && !inGame &&
            shaderState(folders.shaderCache(config)).first == ShaderState.READY
        ) {
            startGame()
        }
    }

    private fun startGame() {
        if (debugRequested || findViewById<CheckBox>(R.id.debug_run)?.isChecked == true) startDebugRun()
        debugRequested = false
        startActivity(Intent(this, GameActivity::class.java))
    }

    // --- Debug run ---------------------------------------------------------------
    // The checkbox under Play: the game writes detailed logs, and when it ends
    // (closed or crashed: its process is gone when the launcher comes back) a
    // summary shows its log and the traces taken, with a report .zip. Kept in
    // preferences: the launcher's process may be ended while the game runs.

    private val debugPrefs get() = getSharedPreferences("debug_run", MODE_PRIVATE)

    private fun startDebugRun() {
        val detailed = config.bool("detailed_logs", false)
        debugPrefs.edit()
            .putBoolean("active", true)
            .putLong("started", System.currentTimeMillis())
            .putBoolean("detailed_before", detailed)
            .putStringSet("traces_before", traceFiles().map { it.name }.toSet())
            .apply()
        if (!detailed) {
            config["detailed_logs"] = "1"  // the game reads it from launcher.cfg
            config.save()
        }
        Log.i(AppFolders.TAG, "debug run: started")
    }

    private fun gameProcessRunning(): Boolean {
        val am = getSystemService(ACTIVITY_SERVICE) as android.app.ActivityManager
        return am.runningAppProcesses.orEmpty().any { it.processName == "$packageName:game" }
    }

    /** Back in the launcher after a debug run's game ended: put Detailed logs back, show the summary. */
    private fun checkDebugRun() {
        if (inGame || !debugPrefs.getBoolean("active", false) || gameProcessRunning()) return
        val prefs = debugPrefs
        val started = prefs.getLong("started", 0L)
        val before = prefs.getStringSet("traces_before", emptySet()).orEmpty()
        prefs.edit().putBoolean("active", false).apply()
        if (!prefs.getBoolean("detailed_before", false) && config.bool("detailed_logs", false)) {
            config.remove("detailed_logs")
            config.save()
            refresh()
        }
        val logs = logFiles().filter { it.lastModified() >= started - 2000 }
        val traces = traceFiles().filter { it.name !in before }.sortedBy { it.name }
        val ended = (logs.map(File::lastModified) + traces.map(File::lastModified)).maxOrNull() ?: started
        // The fault reporter's and the renderer's last words (a crash, a lost GPU).
        val failed = logs.any { log ->
            runCatching {
                log.useLines { lines -> lines.any { "Unhandled fault" in it || "GPU device lost" in it } }
            }.getOrDefault(false)
        }
        Log.i(AppFolders.TAG, "debug run: ended, ${logs.size} logs, ${traces.size} traces, failed $failed")
        showDebugRunSummary(((ended - started) / 1000).coerceAtLeast(0), failed, logs, traces)
    }

    /** A box 16:9 as wide as it's given (a trace picture in the summary's grid). */
    private class Frame16x9(context: android.content.Context) : android.widget.FrameLayout(context) {
        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
            val w = MeasureSpec.getSize(widthMeasureSpec)
            super.onMeasure(MeasureSpec.makeMeasureSpec(w, MeasureSpec.EXACTLY),
                MeasureSpec.makeMeasureSpec(w * 9 / 16, MeasureSpec.EXACTLY))
        }
    }

    /**
     * The debug run's summary: Summary, Logs and Traces tabs (the traces a
     * grid of their pictures, each tapped out of the report or back), the
     * folder, report and Close buttons in one row. A dialog of its own,
     * sized to the screen it's on (most of it; all of a small one) and again
     * whenever that changes (turning the phone doesn't restart the launcher).
     */
    private fun showDebugRunSummary(seconds: Long, failed: Boolean, logs: List<File>, traces: List<File>) {
        val dp = resources.displayMetrics.density
        fun px(v: Int) = (v * dp).toInt()
        fun size(f: File) = Formatter.formatShortFileSize(this, f.length())
        fun picture(t: File) = File(t.parentFile, t.nameWithoutExtension + ".png")
        // The theme's page colours, as every launcher dialog.
        val light = themeColor(this, R.attr.lc_panel_text)
        val dim = themeColor(this, R.attr.lc_panel_text_dim)
        val badColor = themeColor(this, R.attr.lc_bad)
        val accent = ContextCompat.getColor(this, R.color.accent)
        val played = getString(R.string.debug_run_time, seconds / 60, seconds % 60)
        val include = BooleanArray(traces.size) { true }
        val pickedText = { getString(R.string.debug_run_picked, include.count { it }, traces.size) }

        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(px(24), px(20), px(24), px(12))
            background = android.graphics.drawable.GradientDrawable().apply {
                setColor(themeColor(this@LauncherActivity, R.attr.lc_panel))
                cornerRadius = 24 * dp
            }
        }
        box.addView(TextView(this).apply {
            setText(R.string.debug_run_finished)
            setTextColor(light)
            textSize = 22f
            setPadding(0, 0, 0, px(10))
        })
        val tabs = com.google.android.material.tabs.TabLayout(this).apply {
            setBackgroundColor(themeColor(this@LauncherActivity, R.attr.lc_field))
            setTabTextColors(light, accent)
            setSelectedTabIndicatorColor(accent)
        }
        box.addView(tabs)
        // The tab's page: text (Summary, Logs) or the pictures (Traces).
        val pages = android.widget.FrameLayout(this)
        box.addView(pages, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        val content = TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_Body)
            setTextColor(light)
            setTextIsSelectable(true)
            setPadding(0, px(12), 0, px(4))
        }
        val textPage = ScrollView(this).apply { addView(content) }
        pages.addView(textPage)
        val galleryPage = ScrollView(this).apply { isVisible = false }
        val galleryBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        galleryBox.addView(TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_Hint)
            setTextColor(dim)
            setText(R.string.debug_run_pick)
            setPadding(0, px(8), 0, px(8))
        })
        val grid = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        galleryBox.addView(grid)
        galleryPage.addView(galleryBox)
        pages.addView(galleryPage)
        val status = TextView(this).apply { setTextAppearance(R.style.Text_Paper_Hint); setTextColor(dim) }
        box.addView(status)

        // The pictures, decoded small once (the game's are 1280x720 or more).
        val bitmaps = arrayOfNulls<android.graphics.Bitmap>(traces.size)
        var decoding = false
        var columns = 0
        fun buildGrid(wanted: Int) {
            if (wanted == columns && grid.childCount > 0) return
            columns = wanted
            grid.removeAllViews()
            var row: LinearLayout? = null
            for ((i, _) in traces.withIndex()) {
                if (i % columns == 0) {
                    row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; weightSum = columns.toFloat() }
                    grid.addView(row, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT).apply { bottomMargin = px(8) })
                }
                val cell = Frame16x9(this).apply { setPadding(px(3), px(3), px(3), px(3)) }
                val image = ImageView(this).apply {
                    scaleType = ImageView.ScaleType.CENTER_CROP
                    setBackgroundColor(themeColor(this@LauncherActivity, R.attr.lc_field))
                    bitmaps[i]?.let(::setImageBitmap)
                    tag = "thumb$i"
                }
                cell.addView(image, android.widget.FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
                val check = CheckBox(this).apply {
                    buttonTintList = android.content.res.ColorStateList.valueOf(accent)
                    setBackgroundColor(0x99000000.toInt())
                    isClickable = false
                }
                cell.addView(check, android.widget.FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT))
                fun mark() {
                    check.isChecked = include[i]
                    image.alpha = if (include[i]) 1f else 0.35f
                    cell.setBackgroundColor(if (include[i]) accent else 0)
                }
                mark()
                cell.setOnClickListener {
                    include[i] = !include[i]
                    mark()
                }
                row?.addView(cell, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                    marginEnd = if (i % columns < columns - 1) px(8) else 0
                })
            }
            // Empty cells keep the last row's pictures the others' size.
            val rest = (columns - traces.size % columns) % columns
            repeat(rest) { row?.addView(View(this), LinearLayout.LayoutParams(0, 1, 1f)) }
            if (!decoding) {
                decoding = true
                Thread {
                    for ((i, trace) in traces.withIndex()) {
                        val bitmap = runCatching {
                            android.graphics.BitmapFactory.decodeFile(picture(trace).absolutePath,
                                android.graphics.BitmapFactory.Options().apply { inSampleSize = 4 })
                        }.getOrNull() ?: continue
                        runOnUiThread {
                            bitmaps[i] = bitmap
                            grid.findViewWithTag<ImageView>("thumb$i")?.setImageBitmap(bitmap)
                        }
                    }
                }.start()
            }
        }

        val pageTexts = listOf(
            {
                listOf(
                    getString(if (failed) R.string.debug_run_failed else R.string.debug_run_ok, played),
                    "",
                    getString(R.string.debug_run_logs, logs.size, Formatter.formatShortFileSize(this, logs.sumOf { it.length() })),
                    getString(R.string.debug_run_traces, traces.size,
                        Formatter.formatShortFileSize(this, traces.sumOf { it.length() + picture(it).length() })),
                ).joinToString("\n") + if (traces.isEmpty()) "" else "\n" + pickedText()
            },
            { if (logs.isEmpty()) getString(R.string.logs_none) else logs.joinToString("\n") { "${it.name} (${size(it)})" } },
            { getString(R.string.traces_none) },
        )
        for (title in listOf(getString(R.string.debug_run_summary), getString(R.string.section_logs),
                getString(R.string.section_traces))) {
            tabs.addTab(tabs.newTab().setText(title))
        }

        // The report and Close, bottom right.
        fun textButton(text: Int) = Button(this, null, android.R.attr.borderlessButtonStyle).apply {
            setText(text)
            isAllCaps = false
            setTextColor(accent)
        }
        val make = textButton(R.string.debug_run_make)
        val close = textButton(R.string.close)
        box.addView(LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END or Gravity.CENTER_VERTICAL
            addView(make)
            addView(close)
        }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))

        fun showTab(position: Int) {
            content.text = pageTexts[position]()
            content.setTextColor(if (failed && position == 0) badColor else light)
            val gallery = position == 2 && traces.isNotEmpty()
            galleryPage.isVisible = gallery
            textPage.isVisible = !gallery
        }
        tabs.addOnTabSelectedListener(object : com.google.android.material.tabs.TabLayout.OnTabSelectedListener {
            override fun onTabSelected(tab: com.google.android.material.tabs.TabLayout.Tab) = showTab(tab.position)
            override fun onTabUnselected(tab: com.google.android.material.tabs.TabLayout.Tab) {}
            override fun onTabReselected(tab: com.google.android.material.tabs.TabLayout.Tab) {}
        })
        showTab(0)
        LauncherArt.applyFonts(box)

        val dialog = android.app.Dialog(this)
        dialog.requestWindowFeature(android.view.Window.FEATURE_NO_TITLE)
        // Kept clear of the status and navigation bars and any cutout, in
        // either orientation: the insets the window really gets (none when
        // Android already placed it clear of them) go on top of its padding.
        val basePadding = intArrayOf(box.paddingLeft, box.paddingTop, box.paddingRight, box.paddingBottom)
        androidx.core.view.ViewCompat.setOnApplyWindowInsetsListener(box) { v, insets ->
            val bars = insets.getInsets(androidx.core.view.WindowInsetsCompat.Type.systemBars() or
                androidx.core.view.WindowInsetsCompat.Type.displayCutout())
            v.setPadding(basePadding[0] + bars.left, basePadding[1] + bars.top,
                basePadding[2] + bars.right, basePadding[3] + bars.bottom)
            insets
        }
        dialog.setContentView(box)
        dialog.window?.setBackgroundDrawable(android.graphics.drawable.ColorDrawable(android.graphics.Color.TRANSPARENT))
        // Sized to the launcher's own area now: 75% x 80%, all of it below 800 x 600 dp.
        val screen = findViewById<View>(android.R.id.content)
        fun fit() {
            // The visible part (no status or navigation bar): the dialog's window
            // is kept out of those, so sizing it to the whole screen cut the
            // buttons off at the bottom.
            val visible = android.graphics.Rect()
            screen.getWindowVisibleDisplayFrame(visible)
            val w = visible.width().takeIf { it > 0 } ?: resources.displayMetrics.widthPixels
            val h = visible.height().takeIf { it > 0 } ?: resources.displayMetrics.heightPixels
            val small = w / dp < 800 || h / dp < 600
            val dialogW = if (small) w else (w * 0.75f).toInt()
            val dialogH = if (small) h else (h * 0.8f).toInt()
            if (small) dialog.window?.setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            else dialog.window?.setLayout(dialogW, dialogH)
            if (traces.isNotEmpty()) buildGrid(((dialogW - px(48)) / px(220)).coerceIn(2, 5))
        }
        val onResize = View.OnLayoutChangeListener { _, l, t, r, b, ol, ot, or, ob ->
            if (r - l != or - ol || b - t != ob - ot) screen.post { fit() }
        }
        screen.addOnLayoutChangeListener(onResize)
        dialog.setOnDismissListener { screen.removeOnLayoutChangeListener(onResize) }
        fit()
        dialog.show()

        var zip: File? = null
        close.setOnClickListener { dialog.dismiss() }
        make.setOnClickListener {
            val done = zip
            if (done != null) {
                shareFiles(listOf(done), done.name)
                return@setOnClickListener
            }
            val entries = ArrayList<Pair<String, Any>>()
            entries += "system.txt" to DeviceInfo.copyText(this)
            if (folders.config.isFile) entries += "launcher.cfg" to folders.config
            entries += "debug_run.txt" to "Debug run: $seconds s, ${if (failed) "closed with an error" else "closed"}, " +
                "${logs.size} logs, ${traces.size} traces\n"
            for (log in logs) entries += "logs/${log.name}" to log
            for ((i, trace) in traces.withIndex()) {
                if (!include[i]) continue
                entries += "traces/${trace.name}" to trace
                if (picture(trace).isFile) entries += "traces/${picture(trace).name}" to picture(trace)
            }
            make.isEnabled = false
            status.setText(R.string.report_writing)
            writeReportZip(entries) { written, error, _, _ ->
                make.isEnabled = true
                if (written != null) {
                    zip = written
                    status.text = getString(R.string.report_done, written.absolutePath,
                        Formatter.formatShortFileSize(this, written.length()))
                    make.setText(R.string.log_share)
                } else {
                    status.text = getString(R.string.report_failed, error)
                }
            }
        }
    }

    private fun toast(text: String) = Toast.makeText(this, text, Toast.LENGTH_LONG).show()

    // --- Settings › Backup -------------------------------------------------------

    // Backup: what goes in (all by default), what it all weighs now, and a
    // picked backup zip waiting for Restore.
    private var backupParts = BackupService.Part.entries.toMutableSet()
    private var backupSizes: BackupService.Sizes? = null
    private var backupMeasuring = false
    private var restoreUri: Uri? = null
    private var restoreSizes = BackupService.Sizes()
    private val restoreParts = BackupService.Part.entries.toMutableSet()

    private fun partName(p: BackupService.Part) = getString(when (p) {
        BackupService.Part.SETTINGS -> R.string.backup_part_settings
        BackupService.Part.SAVES -> R.string.backup_part_saves
        BackupService.Part.CACHE -> R.string.backup_part_cache
        BackupService.Part.GAME -> R.string.backup_part_game
        BackupService.Part.DLC -> R.string.backup_part_dlc
    })

    private fun partSize(sizes: BackupService.Sizes, p: BackupService.Part): String {
        val files = sizes.files[p] ?: 0L
        if (files == 0L) return getString(R.string.backup_empty)
        val bytes = Formatter.formatShortFileSize(this, sizes.bytes[p] ?: 0L)
        return if (p == BackupService.Part.SETTINGS) bytes
        else resources.getQuantityString(R.plurals.backup_files, files.toInt().coerceAtMost(Int.MAX_VALUE), bytes, files.toInt())
    }

    private fun total(sizes: BackupService.Sizes, parts: Set<BackupService.Part>) =
        Formatter.formatShortFileSize(this, parts.sumOf { sizes.bytes[it] ?: 0L })

    /** Checkboxes for each part, its size beside it; `onChange` after a tap. */
    private fun partBoxes(into: LinearLayout, chosen: MutableSet<BackupService.Part>, sizes: BackupService.Sizes?,
                          present: BackupService.Sizes?, enabled: Boolean, onChange: () -> Unit) {
        into.removeAllViews()
        for (p in BackupService.Part.entries) {
            val there = present == null || (present.files[p] ?: 0L) > 0
            val size = when {
                !there -> getString(R.string.backup_not_in_backup)
                sizes == null -> getString(R.string.backup_measuring)
                else -> partSize(sizes, p)
            }
            into.addView(MaterialCheckBox(this).apply {
                text = "${partName(p)} · $size"
                setTextAppearance(R.style.Text_Paper_Body)
                isChecked = there && p in chosen
                isEnabled = enabled && there
                setOnCheckedChangeListener { _, on ->
                    if (on) chosen += p else chosen -= p
                    onChange()
                }
            })
        }
    }

    private fun refreshBackup() {
        val files = folders.files(config)
        val game = gameFolder()?.takeIf { it.isDirectory }
        if (backupSizes == null && !backupMeasuring) {
            backupMeasuring = true
            config.save()
            val settings = folders.config
            Thread {
                val sizes = BackupService.measure(files, game, settings)
                runOnUiThread {
                    backupMeasuring = false
                    backupSizes = sizes
                    if (!isFinishing && !isDestroyed && section == Section.BACKUP) refreshBackup()
                }
            }.start()
        }
        val running = BackupService.status.state == JobState.RUNNING
        partBoxes(findViewById(R.id.backup_parts), backupParts, backupSizes, null, !running) { showBackupTotals() }
        showRestore()
        showBackupTotals()
        showBackup(BackupService.status)
        LauncherArt.applyFonts(findViewById(R.id.section_backup))
    }

    private fun showBackupTotals() {
        findViewById<TextView>(R.id.backup_total).text = getString(R.string.backup_size,
            backupSizes?.let { total(it, backupParts) } ?: getString(R.string.backup_measuring))
        val running = BackupService.status.state == JobState.RUNNING
        findViewById<Button>(R.id.backup_export).isEnabled = running || backupParts.isNotEmpty()
        findViewById<View>(R.id.backup_restore).findViewWithTag<TextView>("restore_total")?.text =
            getString(R.string.backup_to_restore, total(restoreSizes, restoreParts))
        findViewById<View>(R.id.backup_restore).findViewWithTag<Button>("restore_button")?.isEnabled =
            !running && !inGame && restoreParts.any { (restoreSizes.files[it] ?: 0L) > 0 }
    }

    /** The panel for a picked backup: what it has, what to put back. */
    private fun showRestore() {
        val panel = findViewById<LinearLayout>(R.id.backup_restore)
        panel.removeAllViews()
        val uri = restoreUri
        val running = BackupService.status.state == JobState.RUNNING
        panel.isVisible = uri != null && !(running && BackupService.status.restoring)
        if (uri == null) return
        panel.addView(TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_Heading)
            text = getString(R.string.backup_restore_from, displayName(uri))
        })
        val boxes = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        partBoxes(boxes, restoreParts, restoreSizes, restoreSizes, !running) { showBackupTotals() }
        panel.addView(boxes)
        panel.addView(body("").apply { tag = "restore_total" })
        if ((restoreSizes.files[BackupService.Part.GAME] ?: 0L) > 0) {
            panel.addView(hint(getString(R.string.backup_game_to, restoreGameDir().absolutePath)))
        }
        panel.addView(hint(getString(R.string.backup_replaces)))
        panel.addView(Button(this, null, 0, R.style.Widget_Paper_Button).apply {
            tag = "restore_button"
            setText(R.string.backup_restore)
            setOnClickListener { startRestore() }
        })
        panel.addView(Button(this, null, 0, R.style.Widget_Paper_Button).apply {
            setText(R.string.cancel)
            setOnClickListener {
                restoreUri = null
                showRestore()
            }
        })
    }

    private fun displayName(uri: Uri): String = runCatching {
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
            ?.use { if (it.moveToFirst()) it.getString(0) else null }
    }.getOrNull() ?: uri.lastPathSegment?.substringAfterLast('/') ?: "?"

    private fun showBackup(s: BackupService.Status) {
        if (findViewById<View>(R.id.section_backup) == null) return
        val running = s.state == JobState.RUNNING
        val progress = findViewById<LinearProgressIndicator>(R.id.backup_progress)
        progress.isVisible = running
        if (running && s.totalBytes > 0) {
            progress.isIndeterminate = false
            progress.max = 1000
            progress.progress = (s.doneBytes * 1000 / s.totalBytes).toInt()
        }
        val text = BackupService.statusText(this, s)
        findViewById<TextView>(R.id.backup_status).apply {
            isVisible = text.isNotEmpty()
            this.text = text
        }
        findViewById<Button>(R.id.backup_export).setText(
            if (running && !s.restoring) R.string.cancel else R.string.backup_export)
        findViewById<Button>(R.id.backup_import).isEnabled = !running && !inGame
        if (running && s.restoring) {
            findViewById<View>(R.id.backup_restore).isVisible = false
        }
    }

    private fun askNotifications() {
        if (Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }
    }

    private fun exportBackup(uri: Uri) {
        if (BackupService.status.state == JobState.RUNNING) return
        config.save()
        askNotifications()
        BackupService.export(this, uri, backupParts.toSet(), folders.files(config),
            gameFolder()?.takeIf { it.isDirectory }, folders.config)
        showBackup(BackupService.status)
    }

    /** A backup .zip (shown to choose from) or a settings file (imported now). */
    private fun importPicked(uri: Uri) {
        val head = runCatching {
            contentResolver.openInputStream(uri)?.use { input -> ByteArray(2).also { input.read(it) } }
        }.getOrNull()
        if (head == null || head[0] != 'P'.code.toByte() || head[1] != 'K'.code.toByte()) {
            restoreUri = null
            importSettings(uri)
            return
        }
        val sizes = runCatching {
            contentResolver.openFileDescriptor(uri, "r")?.use { fd ->
                FileInputStream(fd.fileDescriptor).channel.use { BackupService.contents(it) }
            }
        }.getOrNull()
        if (sizes == null) {
            toast(getString(R.string.backup_not_backup))
            return
        }
        restoreUri = uri
        restoreSizes = sizes
        restoreParts.clear()
        restoreParts += BackupService.Part.entries.filter { (sizes.files[it] ?: 0L) > 0 }
        refreshBackup()
    }

    /** Where a restored game goes: the game folder, else the Files folder's game/ (as on desktop). */
    private fun restoreGameDir(): File = gameFolder()?.takeIf { it.isDirectory } ?: File(folders.files(config), "game")

    private fun startRestore() {
        val uri = restoreUri ?: return
        if (inGame || BackupService.status.state == JobState.RUNNING) return
        if (!filesReady()) return
        askNotifications()
        val parts = restoreParts.filter { (restoreSizes.files[it] ?: 0L) > 0 }.toSet()
        BackupService.restore(this, uri, parts, folders.files(config), restoreGameDir(),
            File(folders.root, "launcher.cfg.restored"))
        showBackup(BackupService.status)
        showRestore()
    }

    /** After a restore: the game folder pointed at the game, the settings merged like an import. */
    private fun finishRestore(s: BackupService.Status) {
        val settings = File(s.settingsFile)
        if (s.state == JobState.DONE) {
            restoreUri = null
            val game = File(s.gameDir)
            if (BackupService.Part.GAME in s.parts && File(game, "default.xex").isFile &&
                config["game_data"] != game.absolutePath) {
                config["game_data"] = game.absolutePath
                save()
            }
            if (BackupService.Part.SETTINGS in s.parts && settings.isFile) {
                val lines = runCatching { settings.readLines().filter { it.isNotEmpty() } }.getOrNull()
                settings.delete()
                importSettingsLines(lines)  // recreates the activity
                return
            }
        }
        settings.delete()
        refresh()
    }

    /**
     * A launcher.cfg from this or another device (desktop files are the same
     * format; keys one side doesn't know are ignored there). This device's
     * folders, GPU and window keys stay as they are: another device's would
     * point at folders or a GPU this one doesn't have. Keys the file lacks
     * keep their current values.
     */
    private fun importSettings(uri: Uri) {
        val lines = try {
            contentResolver.openInputStream(uri)?.use { it.readBytes() }
                ?.takeIf { it.size < (1 shl 20) }  // not a settings file anyway
                ?.toString(Charsets.UTF_8)?.lines()?.filter { it.isNotEmpty() }
        } catch (e: Exception) {
            Log.e(AppFolders.TAG, "reading the settings failed", e)
            null
        }
        importSettingsLines(lines)
    }

    private fun importSettingsLines(lines: List<String>?) {
        if (lines == null || lines.firstOrNull()?.startsWith(SETTINGS_HEADER) != true) {
            toast(getString(R.string.backup_not_settings))
            return
        }
        // The file's settings over the current ones: what it doesn't have (a
        // desktop file has no touch layout) stays as it is.
        fun key(line: String) = if (line.startsWith("#")) "" else line.substringBefore('=', "")
        // The folders come along when they exist on this device (a backup of
        // this phone, or the same layout).
        fun folderHere(line: String) =
            key(line) in FOLDER_KEYS && line.substringAfter('=').let { it.isNotEmpty() && File(it).isDirectory }
        val imported = lines.drop(1).filter { key(it).isNotEmpty() && (key(it) !in DEVICE_KEYS || folderHere(it)) }
            .map(::key).toSet()
        val current = folders.config.takeIf { it.isFile }?.readLines()?.filter { it.isNotEmpty() } ?: emptyList()
        val merged = (listOf(SETTINGS_HEADER) +
            current.filter { key(it).isNotEmpty() && key(it) !in imported } +
            lines.drop(1).filter { key(it).isNotEmpty() && key(it) in imported }).toMutableList()
        try {
            ImportGuard.keep(folders.config)
            folders.config.writeText(merged.joinToString("\n", postfix = "\n"))
        } catch (e: Exception) {
            Log.e(AppFolders.TAG, "writing the settings failed", e)
            toast(getString(R.string.backup_failed))
            return
        }
        config = LauncherConfig.load(folders.config)
        toast(getString(R.string.backup_imported))
        applyLanguage()
        recreate()  // every page shows the new values
    }

    companion object {
        /**
         * The app as its icon opens it (the task's root intent): the task
         * comes back as it was, the running game included, or the launcher
         * starts when there is none. For the services' notifications.
         */
        fun openIntent(context: Context): Intent =
            Intent(context, LauncherActivity::class.java)
                .setAction(Intent.ACTION_MAIN)
                .addCategory(Intent.CATEGORY_LAUNCHER)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED)

        // The start's reminder to choose a Files folder: until answered, once
        // per process (the activity can be created twice at start: language,
        // rotation; askForFiles).
        private var askedForFiles = false

        /** Start the game directly (skip_launcher): set by a new launcher, used once by its onResume. */
        private var autoStart = false

        /** What extractPictures last ran for (game, Files folder, add-ons). */
        private var picturesTried = ""

        /** What waits for "All files access": a picker (its index in pickers()) or the Files question. */
        private var pendingPick: Int? = null
        private const val PICK_ASK_FILES = -1

        /** Keys that move or press with a controller (A arrives as itself, or as DPAD_CENTER). */
        private val SHOULDER_KEYS = setOf(
            KeyEvent.KEYCODE_BUTTON_L1, KeyEvent.KEYCODE_BUTTON_R1,
            KeyEvent.KEYCODE_BUTTON_L2, KeyEvent.KEYCODE_BUTTON_R2,
        )
        private val NAV_KEYS = setOf(
            KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN, KeyEvent.KEYCODE_DPAD_LEFT,
            KeyEvent.KEYCODE_DPAD_RIGHT, KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_BUTTON_A,
        )
        private const val KEY_PAGE = "page"
        private const val KEY_SECTION = "section"
        private const val KEY_DRAWER = "drawer"
        // Smaller than the desktop's 50..200: a phone's screen is small already.
        private const val ZOOM_MIN = 70
        private const val ZOOM_MAX = 150
        // Settings › Advanced: launcher.cfg env.NAME=value (src/ui/launcher.cpp).
        private const val ENV_PREFIX = "env."
        private val QUALITY_LEVELS = listOf("off", "low", "medium", "high", "ultra")
        private const val FPS_UNLIMITED_SLOT = 1000  // the frame rate slider's far end
        // Settings › Backup: a settings file's first line (LauncherConfig,
        // LauncherSettings::Serialize), and the keys an import leaves alone.
        private const val SETTINGS_HEADER = "# Asura's Wrath Recompiled launcher settings"
        private val DEVICE_KEYS = setOf("game_data", "data_folder", "gpu", "gpu_driver", "window",
            "monitor", "fullscreen", "exclusive")
        private val FOLDER_KEYS = setOf("game_data", "data_folder")
    }
}
