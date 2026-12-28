package org.asurawrath.recompiled.launcher.pages

import android.content.Intent
import android.widget.CheckBox
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.services.IsoExtractService
import org.asurawrath.recompiled.services.JobState
import org.asurawrath.recompiled.services.ShaderBuildService
import org.asurawrath.recompiled.storage.StorageAccess
import org.asurawrath.recompiled.GameActivity
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Section
import org.asurawrath.recompiled.launcher.LauncherActivity.Page
import org.asurawrath.recompiled.launcher.LauncherActivity.ShaderState

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Play ------------------------------------------------------------------

internal fun LauncherActivity.play(debug: Boolean = false) {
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

internal fun LauncherActivity.playIfBuilt(status: ShaderBuildService.Status) {
    if (!playAfterBuild || status.state == JobState.RUNNING) return
    playAfterBuild = false
    if (status.state == JobState.DONE && !inGame &&
        shaderState(folders.shaderCache(config)).first == ShaderState.READY
    ) {
        startGame()
    }
}

internal fun LauncherActivity.startGame() {
    if (debugRequested || findViewById<CheckBox>(R.id.debug_run)?.isChecked == true) startDebugRun()
    debugRequested = false
    startActivity(Intent(this, GameActivity::class.java))
}
