import java.text.SimpleDateFormat
import java.util.Properties
import java.util.Date

// Asura's Wrath Recompiled for Android: a thin Kotlin activity (SDL's
// SDLActivity) around the same native code as the desktop build. The native
// part is the repo's own CMakeLists.txt, built by the NDK for each ABI.
plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

val repoRoot = rootProject.projectDir.parentFile
val sdlAndroid = File(repoRoot, "thirdparty/rexglue/thirdparty/sdl3/android-project/app/src/main")
// 64-bit only (the guest's address space doesn't fit 32 bits): arm64 for
// phones, x86_64 for emulators and x86 Chromebooks. -Pasura.abis=arm64-v8a
// builds just one.
val abis = (findProperty("asura.abis") as String? ?: "arm64-v8a,x86_64").split(",").map { it.trim() }
// The shader cache versions the game accepts (the launcher checks an
// imported cache against them), from mantra's own header.
val shaderCacheFormat = File(repoRoot, "src/mantra_renderer/shader_cache_format.h").readText()
fun shaderCacheConstant(name: String): String =
    Regex("""constexpr uint32_t $name = (\d+);""").find(shaderCacheFormat)?.groupValues?.get(1)
        ?: error("$name not found in shader_cache_format.h")
val buildDate: String = SimpleDateFormat("yyyy-MM-dd").format(Date())
// About: where this build came from (as src/ui/about_info.cpp: git describe,
// the commit, the build date).
fun git(vararg args: String): String = try {
    val p = ProcessBuilder(listOf("git") + args).directory(repoRoot).redirectErrorStream(true).start()
    val out = p.inputStream.bufferedReader().readText().trim()
    if (p.waitFor() == 0) out else ""
} catch (e: Exception) {
    ""
}

android {
    namespace = "org.asurawrath.recompiled"
    compileSdk = 35
    ndkVersion = "28.2.13676358"

    defaultConfig {
        applicationId = "org.asurawrath.recompiled"
        // Android 10: arm64 devices there ship Vulkan 1.1, and the SDK's
        // shared memory (ASharedMemory) is there.
        minSdk = 28
        targetSdk = 35
        // From git, like the desktop builds: "0.4.4" on a tag, else
        // "0.4.3-17-ga94ca74" (tag, commits since, commit). The code is the
        // commit count, so each newer build installs over an older one.
        versionCode = git("rev-list", "--count", "HEAD").toIntOrNull() ?: 1
        versionName = git("describe", "--tags", "--always").removePrefix("v").ifEmpty { "dev" }
        buildConfigField("int", "SHADER_CACHE_VERSION", shaderCacheConstant("kVersion"))
        buildConfigField("int", "SHADER_CACHE_MIN_VERSION", shaderCacheConstant("kMinVersion"))
        buildConfigField("String", "GIT_VERSION", "\"${git("describe", "--tags", "--always", "--dirty= + changes")}\"")
        buildConfigField("String", "GIT_COMMIT", "\"${git("rev-parse", "--short", "HEAD")}\"")
        buildConfigField("String", "GIT_BRANCH", "\"${git("rev-parse", "--abbrev-ref", "HEAD")}\"")
        buildConfigField("String", "GIT_DATE", "\"${git("log", "-1", "--format=%cs")}\"")
        buildConfigField("String", "BUILD_DATE", "\"$buildDate\"")
        buildConfigField("String", "REPOSITORY_URL", "\"https://github.com/PauloUbirajara/asuras-wrath-recomp\"")
        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DANDROID_STL=c++_shared",
                    // The SDK names its libraries by build type (librexruntimerd.so
                    // for RelWithDebInfo, AGP's choice for release): plain names
                    // for the activity's loadLibrary.
                    "-DCMAKE_BUILD_TYPE=Release",
                    "-DREXGLUE_ENABLE_TRACY=OFF",
                    "-DASURA_DXC_ANDROID_DIR=${File(repoRoot, "out/dxc/jniLibs")}",
                )
                // ccache, when ./build.sh found it (ASURA_CCACHE_PATH): with
                // PCH timestamps left out, objects built on the PCH are cached too.
                System.getenv("ASURA_CCACHE_PATH")?.takeIf { it.isNotEmpty() }?.let { ccache ->
                    arguments += listOf("-DCMAKE_C_COMPILER_LAUNCHER=$ccache",
                                        "-DCMAKE_CXX_COMPILER_LAUNCHER=$ccache")
                    cFlags += listOf("-Xclang", "-fno-pch-timestamp")
                    cppFlags += listOf("-Xclang", "-fno-pch-timestamp")
                }
                // The game library and what it loads: the runtime and the GPU
                // plugin (mantra); and mantra_shadergen (libmantra_shadergen.so, a
                // program: the launcher's shader build).
                // libadrenotools' hooks (custom GPU drivers, arm64; empty elsewhere).
                targets += listOf("asura_wrath", "rexruntime", "rexgpu-mantra",
                                  "mantra_shadergen", "hook_impl", "main_hook",
                                  "file_redirect_hook", "gsl_alloc_hook")
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = File(repoRoot, "CMakeLists.txt")
            version = "3.31.6"
            // Next to the desktop builds (out/build/<preset>).
            buildStagingDirectory = File(repoRoot, "out/build/android-gradle")
        }
    }

    sourceSets["main"].apply {
        // SDL's Java side (SDLActivity and friends), straight from the SDK's SDL.
        java.srcDirs(File(sdlAndroid, "java"), "src/main/kotlin")
        // The launcher's own art (assets/ui), read through the APK's assets.
        assets.srcDirs(File(repoRoot, "assets"))
        // DXC, cross-built by tools/build_dxc_android.sh (mantra_shadergen's).
        jniLibs.srcDirs(File(repoRoot, "out/dxc/jniLibs"))
    }

    // An APK per ABI, plus a universal one with all of them.
    splits {
        abi {
            isEnable = true
            reset()
            include(*abis.toTypedArray())
            isUniversalApk = abis.size > 1
        }
    }

    // One release key for every build, so a new APK installs over the old
    // one: Android refuses an update signed with another key, and the debug
    // key is made anew on each machine (and sandbox) that builds. The key is
    // android/signing/ (keystore.properties + release.jks, not in git), or
    // $ASURA_KEYSTORE_PROPERTIES naming another keystore.properties; without
    // it the debug key is used, with a warning.
    val keystoreProperties = (System.getenv("ASURA_KEYSTORE_PROPERTIES")?.takeIf { it.isNotEmpty() }?.let(::File)
        ?: File(rootProject.projectDir, "signing/keystore.properties"))
    val releaseKey = keystoreProperties.takeIf { it.isFile }?.let { file ->
        val props = Properties().apply { file.inputStream().use { load(it) } }
        signingConfigs.create("release") {
            storeFile = File(file.parentFile, props.getProperty("storeFile"))
            storePassword = props.getProperty("storePassword")
            keyAlias = props.getProperty("keyAlias")
            keyPassword = props.getProperty("keyPassword")
        }
    }
    if (releaseKey == null) {
        logger.warn("No release key ($keystoreProperties): the APK is signed with this machine's debug key " +
            "and won't install over builds signed with another key.")
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = releaseKey ?: signingConfigs.getByName("debug")
        }
    }

    buildFeatures { buildConfig = true }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }

    packaging {
        // The native libraries load from the APK's lib/ folder as files
        // (dlopen of the GPU plugin by path).
        jniLibs.useLegacyPackaging = true
    }
    lint { abortOnError = false }
}

dependencies {
    // The launcher's screen (LauncherActivity): Material components.
    implementation("androidx.appcompat:appcompat:1.7.0")
    implementation("com.google.android.material:material:1.12.0")
}
