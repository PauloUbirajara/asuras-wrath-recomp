# Android build

Two activities:

- **`LauncherActivity`:** the launcher, in Kotlin with Material layouts. It has the game and Files folders, the shader cache (built on the phone or imported), the main settings, and Play. It edits the same `launcher.cfg` the game reads, and loads no native code.
- **`GameActivity`:** SDL's `SDLActivity` running the same native code as the desktop build (`libasura_wrath.so`), in a process of its own. It starts straight into the game, full screen. Quitting ends that process, so each Play starts fresh.

The Kotlin code (`app/src/main/kotlin/org/asurawrath/recompiled/`) is split by area: `GameActivity.kt` at the top (its native methods are named after it), then `launcher/` (the activity's state and lifecycle; each page's functions in `launcher/pages/`), `input/` (controllers, remap, setup), `touch/` (touch controls and skins), `services/` (background jobs), `storage/` (folders and file access), `game/` (progress, DLC, achievements) and `system/` (device info, GPU drivers).

Gradle builds the repo's `CMakeLists.txt` with the NDK for each ABI and packs `libasura_wrath.so`, `librexruntime.so` and the GPU plugins into the APK.

## Requirements

- JDK 17 or newer
- Android SDK in `$ANDROID_HOME` (default `~/Android/Sdk`) with:
  - `platforms;android-35`
  - `build-tools;35.0.0`
  - `ndk;28.2.13676358`
- CMake 3.25 or newer on `PATH`
- Ninja

## Build

```bash
./build.sh --android
```

Gradle leaves the APKs in `android/app/build/outputs/apk/release/`, signed with the debug key. For sharing, copy them to `out/package/` with the version in the name and a `SHA256SUMS-android`:

```bash
tools/package.sh --android
```

It refuses APKs older than the sources (`src/`, `assets/`, `android/app/src/`): a failed build would otherwise leave the previous APKs to be packaged under the new version.

| File | For |
|---|---|
| `…-android-universal.apk` | Any 64-bit device (both ABIs, larger) |
| `…-android-arm64-v8a.apk` | Phones and tablets |
| `…-android-x86_64.apk` | Emulators, x86 Chromebooks |

The first build also cross-builds DXC, the shader compiler `mantra_shadergen` uses, which has no prebuilt Android version: `tools/build_dxc_android.sh` fetches the prebuilt's version (v1.8.2407) into `out/dxc/` and builds `libdxcompiler.so` per ABI, about 8 minutes each. Later builds reuse it. `mantra_shadergen` goes in the APK as `lib/<abi>/libmantra_shadergen.so`, since Android only runs programs from an app's library folder.

32-bit devices aren't supported: the game's memory doesn't fit a 32-bit address space. `ASURA_ABIS=arm64-v8a ./build.sh --android` builds one ABI only, which is faster.

## On the device

- **Requirements:** Android 9 or newer, arm64 or x86_64, Vulkan 1.1.
- **Game files:** **Game › Extract an .iso…** picks the disc image and extracts it to `Android/data/org.asurawrath.recompiled/files/extracted/` (in the background with a progress notification; Stop is there too; it checks the free space first). Or copy an extracted game (the folder with `default.xex`) anywhere on the phone or SD card, then pick it with **Game › Choose folder**. The first pick asks for Android's "All files access", because the game reads its files by path. A game copied to `Android/data/org.asurawrath.recompiled/files/extracted/` is found without picking it and needs no permission.
- **Shader cache:** **Shader cache › Build the shader cache** runs `mantra_shadergen` on the phone, in the background with a progress notification (Stop is there too; the next build continues). It takes much longer than on a computer, so keep the phone charging. Or build it on any computer (Game data › Shaders) and use **Import**: the cache is SPIR-V, the same for every CPU. Shaders the game met that the cache lacks (drawn as black or missing parts) are counted there, and **Add the missing shaders** translates only those into the existing cache.
- **Files:** `launcher.cfg` is in `Android/data/org.asurawrath.recompiled/files/`. Saves, the shader cache and logs go in `asura_wrath_recomp/` next to it, or the folder picked under **Files folder**.
- **In game:** Back opens the in-game menu: the launcher's pages over the paused game (InGameMenuActivity), with Resume, Restart and Quit. The game really waits there (its loop, rendering and sound: `game/frame_rate.h` SetGamePaused), and also while the app is in the background (Home, Recents, another app) with *Settings › Enhancements › Pause the game in the background* (on by default). Settings, the button remap and the controller setup apply when you go back to the game. A Restart (for settings that need one) ends the game, and the launcher starts it again. The desktop's in-game menu (ImGui) isn't used on Android.
- **Controller setup:** Controls › Controller setup, for a controller the game reads wrongly (often the triggers moving the camera and the right stick doing nothing). Tap a control and press it on the controller (10 seconds), or Start setup to go through them all. The prompts give the Xbox and PlayStation names (LT / L2, LB / L1, L3, R3). It records the input SDL will see (SDL's Android button and axis numbering, `SdlPad.kt`) and saves it per controller model in `controller_setup_android.txt`; the game adds it as an SDL mapping for that controller.
- **Button remap:** Controls › Controller: tap a button's row, then press the controller button that should act as it.
- **Extras:** Controls › Extras: Xbox 360 or PlayStation 3 button prompts (the game's and the touch controls'), and Turbo (a held, ticked button repeats; touch controls too).
- **Touch controls:** shown over the game, hidden while a controller is connected (Controls › Touch controls). Hide, between Back and Start at the top, fades the others out; a ring around it counts 1.5 s, then it fades too. Any tap brings them all back. *Navigate menus by touch* (off by default): taps and swipes drive the game's menus and the controls hide there; off, they stay and drive the menus. Touches on menus are ignored for 2 s after controller input. Trace (the camera) traces the next frame for a bug report. Controls › Touch controls › Edit layout opens them full screen: drag one to move it, the sliders set its size and opacity. Controls › Touch controls › Skin imports a `.zip` of PNGs (see the main README; `tools/make_sample_touch_skin.py` builds a sample).
- **Render resolution:** Settings › Display › Render resolution, as a % of 1280x720 (lower is faster); *Separate width and height* sets each on its own, as on the desktop.
- **Graphics:** Settings › Graphics has the same quality choices as the desktop (texture, filtering, model, draw distance and shadow quality) and the effects that can be turned off. Lower ones help on slower phones; they apply at the next game start.
- **Report an issue:** for a wrong picture, trace it first (in game: Back › Trace, or the Trace touch button); then Report an issue › Create report puts the device details, settings, logs, traces and optionally the save into one `.zip` to share. **Debug run** (under Play) runs the game with detailed logs and a check of the game files (hashed during **Extract an .iso…**, so that check is quick); when it closes, the launcher shows its traces and Create report.
- **GPU driver:** Snapdragon and Mali phones can load a custom Vulkan driver .zip (Turnip, PanVK) (Settings › GPU driver, through libadrenotools). With a Turnip build (found by its name or by the library itself), the game sets `TU_DEBUG=noubwc` and `IR3_SHADER_DEBUG=nofp16` and decodes scaled vertex formats on the CPU, against the coloured blocks, tints and exploding vertices seen with custom builds. Each can be changed in Settings › Advanced (an empty `TU_DEBUG=` keeps the driver's default). For depth artifacts (flickering or missing geometry), `MANTRA_DEPTH_FLOAT=1` uses 32-bit float depth instead of D24. If a Turnip build still shows artifacts that the Qualcomm driver doesn't, try `TU_DEBUG=noubwc,nolrz`, then `TU_DEBUG=noubwc,sysmem`, and report which one helped.
- **Launcher size:** − 100% + under the logo, as on the desktop (70% to 150%; tap the percentage for 100%).
- **Language:** Settings › System › Language sets the game's, the achievements' and the launcher's language, as on the desktop, including the *Português (Brasil) - joao13* and *Русский - void2012* fan translations and this project's own *Português (Brasil) - tradução própria* (from the English text, work in progress). Their files come with the APK and are unpacked to `files/assets/translations/` on the first start after an install or update.

## Back button

In game, Back (or Esc, or the controller's menu bind) opens the in-game menu. In the menu, Back closes whatever is on top (the drawer, a section) and then resumes the game.

## Icons

The launcher icons live in `app/src/main/res/mipmap-*/ic_launcher*`: adaptive layers (background, foreground, monochrome) for Android 8+, plus a flat PNG for older launchers. The 512 px store icon is `app/src/main/ic_launcher-playstore.png`.

## Vulkan fallbacks

All fallbacks can be forced on desktop for testing:

- **No dynamic rendering:** the renderer falls back to render passes. Force it with `MANTRA_FORCE_RENDER_PASS=1` (or *Settings > Enhancements > Rendering path* on desktop; `=0` allows dynamic rendering on Intel's Windows driver, where render passes are the default).
- **No BC texture formats:** textures are decoded to RGBA8, R8 or RG8 on load. Force it with `MANTRA_FORCE_BC_DECODE=1`.
- **No 16-bit SNORM rendering** (PanVK; showed as rainbow noise with depth of field on): 16-bit fixed-point render targets are stored in fp16 instead. Force it with `MANTRA_FIXED16_FLOAT=1` (`=0` turns it off).
