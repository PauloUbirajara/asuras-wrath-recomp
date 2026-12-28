package org.asurawrath.recompiled.launcher

import android.content.Context
import android.content.Intent
import android.content.res.Configuration
import android.hardware.input.InputManager
import android.net.Uri
import android.os.Bundle
import android.text.format.DateFormat
import android.util.TypedValue
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.ImageButton
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.appcompat.app.AppCompatDelegate
import androidx.appcompat.widget.TooltipCompat
import androidx.core.content.ContextCompat
import androidx.core.os.LocaleListCompat
import androidx.core.view.GravityCompat
import androidx.core.view.isVisible
import androidx.core.widget.NestedScrollView
import androidx.drawerlayout.widget.DrawerLayout
import com.google.android.material.chip.Chip
import com.google.android.material.chip.ChipGroup
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.textfield.MaterialAutoCompleteTextView
import java.io.File
import org.asurawrath.recompiled.BuildConfig
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.Achievements
import org.asurawrath.recompiled.game.Dlc
import org.asurawrath.recompiled.game.GameProgress
import org.asurawrath.recompiled.input.PadState
import org.asurawrath.recompiled.input.PadStyle
import org.asurawrath.recompiled.services.BackupService
import org.asurawrath.recompiled.services.DlcInstallService
import org.asurawrath.recompiled.services.IsoExtractService
import org.asurawrath.recompiled.services.JobState
import org.asurawrath.recompiled.services.ShaderBuildService
import org.asurawrath.recompiled.storage.AppFolders
import org.asurawrath.recompiled.storage.ImportGuard
import org.asurawrath.recompiled.storage.StorageAccess
import org.asurawrath.recompiled.system.GpuDrivers
import org.asurawrath.recompiled.input.ButtonRemap
import org.asurawrath.recompiled.input.ControllerSetup
import org.asurawrath.recompiled.input.ListenOverlay
import org.asurawrath.recompiled.input.PadTestView
import org.asurawrath.recompiled.input.SdlPad
import org.asurawrath.recompiled.touch.TouchControlsView
import org.asurawrath.recompiled.launcher.pages.addDlc
import org.asurawrath.recompiled.launcher.pages.afterAccess
import org.asurawrath.recompiled.launcher.pages.askForFiles
import org.asurawrath.recompiled.launcher.pages.aspectName
import org.asurawrath.recompiled.launcher.pages.buildShaders
import org.asurawrath.recompiled.launcher.pages.checkDebugRun
import org.asurawrath.recompiled.launcher.pages.choose
import org.asurawrath.recompiled.launcher.pages.chosen
import org.asurawrath.recompiled.launcher.pages.closeChooser
import org.asurawrath.recompiled.launcher.pages.currentDriverLabel
import org.asurawrath.recompiled.launcher.pages.dlcShadersMissing
import org.asurawrath.recompiled.launcher.pages.episodeCount
import org.asurawrath.recompiled.launcher.pages.episodes
import org.asurawrath.recompiled.launcher.pages.exportBackup
import org.asurawrath.recompiled.launcher.pages.extractIso
import org.asurawrath.recompiled.launcher.pages.extractPictures
import org.asurawrath.recompiled.launcher.pages.filesChosen
import org.asurawrath.recompiled.launcher.pages.filesReady
import org.asurawrath.recompiled.launcher.pages.finishRestore
import org.asurawrath.recompiled.launcher.pages.folderPicked
import org.asurawrath.recompiled.launcher.pages.gameFolder
import org.asurawrath.recompiled.launcher.pages.gameFound
import org.asurawrath.recompiled.launcher.pages.graphicsSummary
import org.asurawrath.recompiled.launcher.pages.hideSystemBars
import org.asurawrath.recompiled.launcher.pages.importPicked
import org.asurawrath.recompiled.launcher.pages.importSaveFrom
import org.asurawrath.recompiled.launcher.pages.importShaders
import org.asurawrath.recompiled.launcher.pages.importTouchSkin
import org.asurawrath.recompiled.launcher.pages.installDriver
import org.asurawrath.recompiled.launcher.pages.language
import org.asurawrath.recompiled.launcher.pages.languageName
import org.asurawrath.recompiled.launcher.pages.logFiles
import org.asurawrath.recompiled.launcher.pages.navigateWithPad
import org.asurawrath.recompiled.launcher.pages.openDropdown
import org.asurawrath.recompiled.launcher.pages.overGame
import org.asurawrath.recompiled.launcher.pages.padSteps
import org.asurawrath.recompiled.launcher.pages.pickFiles
import org.asurawrath.recompiled.launcher.pages.play
import org.asurawrath.recompiled.launcher.pages.playIfBuilt
import org.asurawrath.recompiled.launcher.pages.quality
import org.asurawrath.recompiled.launcher.pages.refresh
import org.asurawrath.recompiled.launcher.pages.refreshAchievements
import org.asurawrath.recompiled.launcher.pages.refreshBackup
import org.asurawrath.recompiled.launcher.pages.refreshDlc
import org.asurawrath.recompiled.launcher.pages.refreshEnv
import org.asurawrath.recompiled.launcher.pages.refreshLogs
import org.asurawrath.recompiled.launcher.pages.refreshPad
import org.asurawrath.recompiled.launcher.pages.refreshProgress
import org.asurawrath.recompiled.launcher.pages.refreshReport
import org.asurawrath.recompiled.launcher.pages.refreshSaves
import org.asurawrath.recompiled.launcher.pages.refreshTraces
import org.asurawrath.recompiled.launcher.pages.renderPercentText
import org.asurawrath.recompiled.launcher.pages.resume
import org.asurawrath.recompiled.launcher.pages.save
import org.asurawrath.recompiled.launcher.pages.scanFiles
import org.asurawrath.recompiled.launcher.pages.scanSaves
import org.asurawrath.recompiled.launcher.pages.setOverlay
import org.asurawrath.recompiled.launcher.pages.setUpAbout
import org.asurawrath.recompiled.launcher.pages.setUpControls
import org.asurawrath.recompiled.launcher.pages.setUpFiles
import org.asurawrath.recompiled.launcher.pages.setUpInGame
import org.asurawrath.recompiled.launcher.pages.setUpNav
import org.asurawrath.recompiled.launcher.pages.setUpSettings
import org.asurawrath.recompiled.launcher.pages.shaderState
import org.asurawrath.recompiled.launcher.pages.shaderText
import org.asurawrath.recompiled.launcher.pages.showBackup
import org.asurawrath.recompiled.launcher.pages.showChooser
import org.asurawrath.recompiled.launcher.pages.showDlcInstall
import org.asurawrath.recompiled.launcher.pages.showIsoExtract
import org.asurawrath.recompiled.launcher.pages.showPadTest
import org.asurawrath.recompiled.launcher.pages.showShaderBuild
import org.asurawrath.recompiled.launcher.pages.showSplash
import org.asurawrath.recompiled.launcher.pages.shownProgress
import org.asurawrath.recompiled.launcher.pages.startGame
import org.asurawrath.recompiled.launcher.pages.testing
import org.asurawrath.recompiled.launcher.pages.toast
import org.asurawrath.recompiled.launcher.pages.total
import org.asurawrath.recompiled.launcher.pages.touchSummary
import org.asurawrath.recompiled.launcher.pages.traceFiles
import org.asurawrath.recompiled.launcher.pages.turboSet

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
 * This file has the activity's state and its lifecycle; each page's
 * functions are extensions of it in pages/ (Settings.kt, Controls.kt, ...).
 *
 * It edits launcher.cfg (LauncherConfig) and starts GameActivity. In game,
 * Back opens it again (InGameMenuActivity): the game's own menu, as there is
 * no other on Android.
 */
open class LauncherActivity : AppCompatActivity() {
    /** InGameMenuActivity: over the running game (Resume, Restart, Quit; no shader build). */
    internal open val inGame = false

    internal lateinit var folders: AppFolders
    internal lateinit var config: LauncherConfig
    internal lateinit var drivers: GpuDrivers
    internal var binding = false  // filling the views: their listeners don't save
    internal var drawer: DrawerLayout? = null  // in game only (the split layout has none)
    /**
     * Before Play: the landscape layout (activity_launcher_split.xml), the
     * menu on the right in place of the drawer. In game: the drawer layout.
     */
    internal val split get() = !inGame && launcherTheme.split
    /** Split: the menu shown on the right (Menu in the breadcrumb), not a page. */
    internal var menuShown = false
    /** The launcher's zoom (launcher.cfg ui_zoom, as the desktop's − 100% +) when it opened: the density's, set in attachBaseContext. */
    internal var uiZoom = 100
    /** The zoom shown: uiZoom, or one picked since (the content scaled, ZoomFrame, until the next start). */
    internal var shownZoom = 100
    /** Settings › System › Theme (LauncherTheme.kt), read in attachBaseContext. */
    internal var launcherTheme: LauncherTheme = ParchmentTheme
    internal lateinit var zoomFrame: ZoomFrame

    /**
     * A section of a page: its view, its name; `enabled` false: listed, greyed
     * (not on Android yet). Each says what its list row reads and what it
     * reloads when shown (and when the settings are bound again, unless
     * [refreshOnBind] is false).
     */
    internal enum class Section(val view: Int, val title: Int, val enabled: Boolean = true) {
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

    internal enum class Page(val menu: Int, val title: Int, val sections: List<Section>, val view: Int = 0) {
        GAME(R.id.menu_game, R.string.page_game,
            listOf(Section.FOLDERS, Section.DLC, Section.SHADERS, Section.SAVES, Section.PROGRESS)),
        CONTROLS(R.id.menu_controls, R.string.page_controls, listOf(Section.TEST, Section.CONTROLLER, Section.SETUP, Section.TOUCH, Section.EXTRAS)),
        ACHIEVEMENTS(R.id.menu_achievements, R.string.page_achievements, emptyList(), R.id.page_achievements),
        SETTINGS(R.id.menu_settings, R.string.page_settings, listOf(Section.SYSTEM, Section.DISPLAY, Section.GRAPHICS, Section.ENHANCEMENTS, Section.GPU, Section.BACKUP, Section.ADVANCED)),
        REPORT(R.id.menu_report, R.string.page_report, listOf(Section.REPORT, Section.LOGS, Section.TRACES)),
        ABOUT(R.id.menu_about, R.string.page_about, emptyList(), R.id.page_about),
    }
    internal var page = Page.GAME
    internal var lastBack = 0L  // the last Back that only warned (press twice to leave)
    internal var section: Section? = null
    internal val summaries = HashMap<Section, TextView>()  // the list's state lines

    internal val pad = PadState()
    internal val inputListener = object : InputManager.InputDeviceListener {
        override fun onInputDeviceAdded(deviceId: Int) = refreshPad()
        override fun onInputDeviceRemoved(deviceId: Int) {
            if (pad.device?.id == deviceId) pad.device = null
            refreshPad()
        }
        override fun onInputDeviceChanged(deviceId: Int) = refreshPad()
    }

    internal val pickGame = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let { folderPicked(it, files = false) }
    }
    internal val pickFiles = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let { folderPicked(it, files = true) }
    }
    internal val pickShaders = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::importShaders)
    }
    internal val pickIso = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::extractIso)
    }
    internal val pickDlc = registerForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris ->
        if (uris.isNotEmpty()) addDlc(uris)
    }
    internal val pickDriver = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::installDriver)
    }
    internal val importSettingsFrom = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::importPicked)
    }
    internal val exportBackupTo = registerForActivityResult(
        ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        uri?.let(::exportBackup)
    }
    internal val pickSave = registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let(::importSaveFrom)
    }
    internal val pickTouchSkin = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(::importTouchSkin)
    }

    /**
     * Every dialog here: Guide is handled in a dialog too (its own window,
     * which the activity's dispatchKeyEvent never sees), or Android turns it
     * into its fallback key (Home on some phones) and leaves the game.
     */
    internal fun dialog(): MaterialAlertDialogBuilder = MaterialAlertDialogBuilder(this)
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
    internal val screenWidthDp get() = resources.configuration.screenWidthDp * 100 / shownZoom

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
        stepsFrom = android.os.SystemClock.uptimeMillis() + STEPS_SETTLE_MS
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
    internal fun readyToStart(): Boolean {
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
    internal var themeChanging = false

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
    internal fun setUpZoom() {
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

    internal fun showZoom() {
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
    internal fun setZoom(percent: Int) {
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
    internal val languages = listOf(
        3 to ("Deutsch" to "de"), 1 to ("English" to "en"), 5 to ("Español" to "es"),
        4 to ("Français" to "fr"), 6 to ("Italiano" to "it"),
        *Translation.ALL.map { it.language to (it.name to it.locale) }.toTypedArray(),
        2 to ("日本語" to "ja"),
    )

    /** Sets the app's language to launcher.cfg's (AppCompat recreates the activity when it changes). */
    /** True when it changed the language: the launcher is recreated. */
    internal fun applyLanguage(): Boolean {
        val id = config.int("language", 1)
        val tag = languages.firstOrNull { it.first == id }?.second?.second ?: "en"
        if (AppCompatDelegate.getApplicationLocales().toLanguageTags() != tag) {
            AppCompatDelegate.setApplicationLocales(LocaleListCompat.forLanguageTags(tag))
            return true
        }
        return false
    }

    // --- Pages, sections, breadcrumb ------------------------------------------

    internal fun setUpPages(savedInstanceState: Bundle?) {
        drawer = findViewById(R.id.drawer)
        // The drawer is the home screen (Play one tap away): it fills the
        // screen. DrawerLayout's MATCH_PARENT keeps a 64dp margin, so the width
        // is set. Again on each rotation.
        // The width as the drawer has it when the post runs, not when it was
        // posted: switching through Recents lays it out at a passing size
        // first, and that post came after the full size's (which then saw
        // nothing to change), leaving the sidebar narrow.
        drawer?.addOnLayoutChangeListener { d, left, _, right, _, oldLeft, _, oldRight, _ ->
            if (right - left == oldRight - oldLeft) return@addOnLayoutChangeListener
            d.post {
                val sidebar = findViewById<View>(R.id.sidebar)
                val width = d.width
                if (width > 0 && sidebar.layoutParams.width != width) {
                    sidebar.layoutParams = sidebar.layoutParams.apply { this.width = width }
                }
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
    internal fun menuAtStart() = config["menu_at_start"] != "0"

    /** The menu is up: the drawer open, or (split) the pages on the right. */
    internal fun menuOpen() = if (split) menuShown else drawer?.isDrawerOpen(GravityCompat.START) == true

    /** Split: the menu on the right, the breadcrumb only "Menu"; the page shown stays lit in it. */
    internal fun showMenu() {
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
    internal fun showPage(p: Page, s: Section? = null) {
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

    internal fun selectable() = TypedValue().let {
        theme.resolveAttribute(android.R.attr.selectableItemBackground, it, true)
        ContextCompat.getDrawable(this, it.resourceId)
    }

    /** The page's sections as rows: the name, a line of its state, a chevron. */
    internal fun showList() {
        val list = findViewById<LinearLayout>(R.id.section_list)
        list.removeAllViews()
        summaries.clear()
        for (s in page.sections.filter { it != Section.GPU || GpuDrivers.supported }) {
            list.addView(row(getString(s.title), summary(s), s.enabled, { summaries[s] = it }) { showPage(page, s) })
        }
        LauncherArt.applyFonts(list)
    }

    internal fun row(title: String, summary: String?, enabled: Boolean = true, summaryView: ((TextView) -> Unit)? = null,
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

    internal fun hint(text: String) = TextView(this).apply {
        setTextAppearance(R.style.Text_Paper_Hint)
        this.text = text
        setPadding(0, (8 * resources.displayMetrics.density).toInt(), 0, 0)
    }

    /** A section's line in the list. */
    internal fun summary(s: Section): String? = s.summary(this)

    internal fun percent(fraction: Double) = (fraction * 100 + 0.5).toInt()

    // --- Advanced: environment variables -----------------------------------------
    // launcher.cfg env.NAME=value lines; the game sets them when it starts
    // (src/ui/launcher.cpp ApplyEnvironment), as the desktop's Settings › Advanced.

    internal val envName = Regex("[A-Za-z_][A-Za-z0-9_]*")

    // --- Folders ---------------------------------------------------------------

    internal var filesDialog: androidx.appcompat.app.AlertDialog? = null

    override fun onDestroy() {
        // Closed, not crashed (but not a recreate, which is a start of its own).
        if (isFinishing) ImportGuard.started(folders.config)
        // Closed with the activity (not answered): asked again by the next one.
        filesDialog?.dismiss()
        filesDialog = null
        super.onDestroy()
    }

    // --- Shader cache ----------------------------------------------------------

    internal enum class ShaderState { READY, MISSING, OUTDATED, UNKNOWN }

    // --- Downloadable content -------------------------------------------------------

    internal var dlcHandled: DlcInstallService.Status? = null
    internal var dlcConfirm: String? = null  // the package a Remove was tapped for (tap again)

    internal val dlcMessages = object : Dlc.Messages {
        override val notPackage = ""
        override val titleUpdate = ""
        override fun otherGame(title: String) = ""
        override fun notAddOn(type: String) = ""
    }

    // --- Saves -----------------------------------------------------------------

    internal data class Save(val name: String, val profile: String, val folder: File, val header: File,
                            val bytes: Long, val modified: Long, val files: List<File>)

    /** Game data › Progress shows this slot's story (id); empty: the one in use. */
    internal var progressSlot = ""

    /** Achievements' filter: 0 all, 1 unlocked, 2 locked. */
    internal var achievementsFilter = 0

    /** Achievements shows this slot's unlocks (id); empty: the one in use. */
    internal var achievementsSlot = ""

    // --- Saves › Missing your save? ----------------------------------------------

    internal class FoundSave(val save: Uri, val achievements: Uri?, val path: String)

    // --- Achievements -------------------------------------------------------------

    internal val iconCache = HashMap<String, android.graphics.Bitmap?>()

    // --- Report an issue › Report -------------------------------------------

    // Logs and traces: last, all, none, or the picked ones (file names).
    /** Which logs (or traces) go in the report: each says which files, and its hint. */
    internal enum class ReportMode {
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
    internal var reportLogs = ReportMode.LAST
    internal var reportTraces = ReportMode.LAST
    internal val pickedLogs = HashSet<String>()
    internal val pickedTraces = HashSet<String>()
    internal var reportZip: File? = null
    internal var reportRunning = false

    // --- Controls --------------------------------------------------------------

    internal lateinit var setups: SdlPad.Setups
    internal lateinit var setup: ControllerSetup
    internal lateinit var remap: ButtonRemap
    /** Whether setup / remap exist yet (for the page files: lateinit checks only work here). */
    internal val setupReady get() = ::setup.isInitialized
    internal val remapReady get() = ::remap.isInitialized

    /** A list that never filters: AutoCompleteTextView filters by the text it shows. */
    internal fun choiceAdapter(names: List<String>) = object : ArrayAdapter<String>(this, R.layout.dropdown_item, names) {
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

    internal val listenOverlay by lazy { ListenOverlay(this) }

    /** The dropdowns made (showDropdown), to know when one's list is open. */
    internal val dropdowns = java.util.Collections.newSetFromMap(java.util.WeakHashMap<MaterialAutoCompleteTextView, Boolean>())

    /** A dropdown's choices, for the cursor (showChooser): over the page, under the cursor. */
    internal var chooser: View? = null

    /** The controller's cursor in the menu (MenuNav.kt), in the look chosen. */
    internal var nav: CursorNav? = null
    /** The game's cursor picture, once read (null: not extracted yet). */
    internal var cursorArt: android.graphics.Bitmap? = null

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_DOWN) nav?.onTouch()
        return super.dispatchTouchEvent(event)
    }

    /** Controls › Test's dialog shown: it has the controller. */
    internal var padTestShown = false

    /**
     * The test takes the controller: from its opening until B is held for a
     * second, which gives the cursor back with the dialog left open (to
     * Close it, or set its sliders); a tap on the controller's drawing
     * takes it again.
     */
    internal var padTestHeld = false

    // The controller goes to the test view (and is kept from moving the
    // focus or going Back while it shows).
    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (section == Section.SETUP && setup.onMotion(event)) {
            heldForSteps { pad.onMotion(event) }
            return true
        }
        if (pad.onMotion(event) && (testing() || remap.onPad())) {
            stepButtons = pad.buttons
            findViewById<PadTestView>(R.id.pad_test).invalidate()
            return true
        }
        if (event.source and android.view.InputDevice.SOURCE_JOYSTICK == android.view.InputDevice.SOURCE_JOYSTICK &&
            !setup.isListening && !remap.onPad()) padSteps()
        if (openDropdown() == null && nav?.onMotion(event, pad) == true) return true
        return super.dispatchGenericMotionEvent(event)
    }

    /** B held in Controls › Test or Setup left them: its events until it is up. */
    internal var heldBackLeft = false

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
        if (section == Section.SETUP && setup.onKey(event)) {
            heldForSteps { pad.onKey(event) }
            return true
        }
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
        if (padKey && remap.onPad()) {
            stepButtons = pad.buttons
            return true
        }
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

    /** The controller's buttons padSteps last saw. */
    internal var stepButtons = 0

    /**
     * Until then (uptime ms), padSteps only takes the buttons in as seen:
     * those held as the launcher comes up (the in-game menu's button
     * combination, a trigger resting past its threshold) aren't presses, and
     * the first event would otherwise read them as one (RT from the Game page
     * opened Controls › Test).
     */
    internal var stepsFrom = 0L

    /**
     * An event the controller's setup or remap took: the buttons it leaves
     * held count as seen by padSteps, so the LT / RT just assigned (still
     * down when listening ends) doesn't then change the page or section.
     */
    private inline fun heldForSteps(feed: () -> Unit) {
        feed()
        stepButtons = pad.buttons
    }

    // --- Settings --------------------------------------------------------------

    // Switch -> launcher.cfg key, and the native launcher's default.
    internal val switches = listOf(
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
        R.id.touch_menus to "touch_menus",
        R.id.skip_launcher to "skip_launcher",
    )
    // Turbo chips -> PadState.NAMES (launcher.cfg turbo=a,b,...).
    internal val turboChips = listOf(
        R.id.turbo_a to "a", R.id.turbo_b to "b", R.id.turbo_x to "x",
        R.id.turbo_y to "y", R.id.turbo_lb to "lb", R.id.turbo_rb to "rb",
    )
    internal val switchDefaults = mapOf(
        "show_fps" to false, "skip_intro" to false, "no_letterbox" to false, "smooth_cutscenes" to true, "native_video" to true, "native_hud" to true, "msaa" to true, "fxaa" to false, "no_compression" to false, "dlc_shaders" to false, "toasts" to true, "detailed_logs" to false, "log_files" to true, "trace_picture" to true,
        "fx_bloom" to true, "fx_depth_of_field" to true, "fx_motion_blur" to true, "fx_radial_blur" to true,
        "fx_ambient_occlusion" to true, "fx_light_shafts" to true, "fx_lens_flares" to true,
        "fx_distortion" to true, "touch_show" to true, "touch_hide_with_pad" to true,
        "touch_menus" to false, "skip_launcher" to false,
    )

    // Settings › Graphics quality levels (src/game/graphics_effects.h
    // kGraphicsQualities: the same keys and levels; "high" is the game's).
    internal val qualities = listOf(
        "textures" to listOf("low", "medium", "high"),
        "filtering" to listOf("low", "medium", "high", "ultra"),
        "models" to listOf("low", "medium", "high"),
        "draw_distance" to listOf("low", "medium", "high", "ultra"),
        "shadows" to listOf("off", "low", "medium", "high", "ultra"),
    )
    internal val qualitySelects = mapOf(
        "textures" to R.id.quality_textures_select, "filtering" to R.id.quality_filtering_select,
        "models" to R.id.quality_models_select, "draw_distance" to R.id.quality_draw_distance_select,
        "shadows" to R.id.quality_shadows_select,
    )
    internal val textureResolutions = listOf("auto", "full", "half", "quarter", "eighth")
    internal val fpsChips = listOf(R.id.fps_30 to 30, R.id.fps_60 to 60, R.id.fps_120 to 120, R.id.fps_unlimited to 0)

    internal val aspectRows = mapOf(
        "fit" to (R.id.aspect_fit to R.id.aspect_fit_info),
        "fill" to (R.id.aspect_fill to R.id.aspect_fill_info),
        "stretch" to (R.id.aspect_stretch to R.id.aspect_stretch_info),
        "widescreen" to (R.id.aspect_widescreen to R.id.aspect_widescreen_info),
    )

    internal val upscalers =
        listOf("bilinear", "nearest", "sharp_bilinear", "bicubic", "fsr1", "nis", "sgsr")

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
    internal var overlay = false

    // The bars come back with a dialog or the keyboard: hidden again after.
    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    // --- Play ------------------------------------------------------------------

    /** Debug (split) or the Debug run box (in game's layout): this Play is a debug run. */
    internal var debugRequested = false

    /** Play asked for the shader build: start the game when it's done. */
    internal var playAfterBuild = false

    // --- Debug run ---------------------------------------------------------------
    // The checkbox under Play: the game writes detailed logs, and when it ends
    // (closed or crashed: its process is gone when the launcher comes back) a
    // summary shows its log and the traces taken, with a report .zip. Kept in
    // preferences: the launcher's process may be ended while the game runs.

    internal val debugPrefs get() = getSharedPreferences("debug_run", MODE_PRIVATE)

    /** A box 16:9 as wide as it's given (a trace picture in the summary's grid). */
    internal class Frame16x9(context: android.content.Context) : android.widget.FrameLayout(context) {
        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
            val w = MeasureSpec.getSize(widthMeasureSpec)
            super.onMeasure(MeasureSpec.makeMeasureSpec(w, MeasureSpec.EXACTLY),
                MeasureSpec.makeMeasureSpec(w * 9 / 16, MeasureSpec.EXACTLY))
        }
    }

    // --- Settings › Backup -------------------------------------------------------

    // Backup: what goes in (all by default), what it all weighs now, and a
    // picked backup zip waiting for Restore.
    internal var backupParts = BackupService.Part.entries.toMutableSet()
    internal var backupSizes: BackupService.Sizes? = null
    internal var backupMeasuring = false
    internal var restoreUri: Uri? = null
    internal var restoreSizes = BackupService.Sizes()
    internal val restoreParts = BackupService.Part.entries.toMutableSet()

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
        internal var askedForFiles = false

        /** Start the game directly (skip_launcher): set by a new launcher, used once by its onResume. */
        internal var autoStart = false

        /** What extractPictures last ran for (game, Files folder, add-ons). */
        internal var picturesTried = ""

        /** What waits for "All files access": a picker (its index in pickers()) or the Files question. */
        internal var pendingPick: Int? = null
        internal const val PICK_ASK_FILES = -1

        /** Keys that move or press with a controller (A arrives as itself, or as DPAD_CENTER). */
        internal val SHOULDER_KEYS = setOf(
            KeyEvent.KEYCODE_BUTTON_L1, KeyEvent.KEYCODE_BUTTON_R1,
            KeyEvent.KEYCODE_BUTTON_L2, KeyEvent.KEYCODE_BUTTON_R2,
        )
        internal val NAV_KEYS = setOf(
            KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN, KeyEvent.KEYCODE_DPAD_LEFT,
            KeyEvent.KEYCODE_DPAD_RIGHT, KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_BUTTON_A,
        )
        private const val STEPS_SETTLE_MS = 400L
        internal const val KEY_PAGE = "page"
        internal const val KEY_SECTION = "section"
        internal const val KEY_DRAWER = "drawer"
        // Smaller than the desktop's 50..200: a phone's screen is small already.
        internal const val ZOOM_MIN = 70
        internal const val ZOOM_MAX = 150
        // Settings › Advanced: launcher.cfg env.NAME=value (src/ui/launcher.cpp).
        internal const val ENV_PREFIX = "env."
        internal val QUALITY_LEVELS = listOf("off", "low", "medium", "high", "ultra")
        internal const val FPS_UNLIMITED_SLOT = 1000  // the frame rate slider's far end
        // Settings › Backup: a settings file's first line (LauncherConfig,
        // LauncherSettings::Serialize), and the keys an import leaves alone.
        internal const val SETTINGS_HEADER = "# Asura's Wrath Recompiled launcher settings"
        internal val DEVICE_KEYS = setOf("game_data", "data_folder", "gpu", "gpu_driver", "window",
            "monitor", "fullscreen", "exclusive")
        internal val FOLDER_KEYS = setOf("game_data", "data_folder")
    }
}
