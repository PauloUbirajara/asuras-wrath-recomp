package org.asurawrath.recompiled.touch

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import java.io.File
import java.util.zip.ZipInputStream
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.input.PadStyle
import org.asurawrath.recompiled.launcher.LauncherConfig
import org.asurawrath.recompiled.storage.AppFolders

/**
 * What the touch controls look like: each control's art, by its
 * TouchControlsView id (a b x y lb rb lt rt back start ls rs). One
 * implementation per kind of skin; [TouchSkins.of] picks launcher.cfg
 * touch_skin='s (Controls › Touch controls › Skin).
 *
 * A skin may leave controls out: those keep the button family's Kenney art
 * (Controls › Extras › Button prompts), so a skin of only A B X Y works.
 */
interface TouchSkin {
    /** launcher.cfg touch_skin= for it. */
    val id: String

    /** Its name in the Skin dropdown. */
    fun name(context: Context): String

    /** A control's art, null for none (then the family's Kenney art). */
    fun bitmap(context: Context, control: String): Bitmap?
}

/** Kenney's input prompts (CC0) for a button family: the app's own art (res/drawable-nodpi/touch_*.png). */
class KenneyTouchSkin(private val style: PadStyle) : TouchSkin {
    override val id = if (style.playStation) TouchSkins.KENNEY_PLAYSTATION else TouchSkins.KENNEY_XBOX

    override fun name(context: Context) = context.getString(R.string.touch_skin_kenney, style.title)

    override fun bitmap(context: Context, control: String): Bitmap? =
        style.touchArt(control).takeIf { it != 0 }?.let { BitmapFactory.decodeResource(context.resources, it) }
}

/**
 * One the player added (TouchSkins.import): a folder of PNGs, one per
 * control, named by its id (a.png, ls.png...). Its skin.txt may name it
 * (name=) and point a control at another file in the folder (a=cross.png),
 * so a pack made for something else needs no renaming.
 */
class CustomTouchSkin(val folder: File) : TouchSkin {
    override val id = TouchSkins.CUSTOM_PREFIX + folder.name

    private val entries: Map<String, String> by lazy {
        val f = File(folder, TouchSkins.MANIFEST)
        if (!f.isFile) emptyMap() else f.readLines().mapNotNull { line ->
            val text = line.substringBefore('#').trim()
            val eq = text.indexOf('=')
            if (eq <= 0) null else text.substring(0, eq).trim().lowercase() to text.substring(eq + 1).trim()
        }.toMap()
    }

    override fun name(context: Context) = entries["name"]?.takeIf { it.isNotEmpty() } ?: folder.name

    /** The controls it draws (its own files or skin.txt entries). */
    fun controls(): List<String> = TouchSkins.CONTROLS.filter { file(it) != null }

    private fun file(control: String): File? {
        val named = entries[control]?.let { File(folder, it) }?.takeIf { it.isFile && inside(it) }
        return named ?: File(folder, "$control.png").takeIf { it.isFile }
    }

    private fun inside(f: File) = f.canonicalPath.startsWith(folder.canonicalPath + File.separator)

    override fun bitmap(context: Context, control: String): Bitmap? = file(control)?.let { f ->
        // Large art is drawn at most ~250 dp across: decoded smaller.
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(f.path, bounds)
        var sample = 1
        while (maxOf(bounds.outWidth, bounds.outHeight) / (sample * 2) >= TouchSkins.MAX_ART_PX) sample *= 2
        BitmapFactory.decodeFile(f.path, BitmapFactory.Options().apply { inSampleSize = sample })
    }
}

/** A skin over another: its art where it has some, the other's elsewhere. */
private class FallbackTouchSkin(private val skin: TouchSkin, private val fallback: TouchSkin) : TouchSkin {
    override val id get() = skin.id
    override fun name(context: Context) = skin.name(context)
    override fun bitmap(context: Context, control: String) =
        skin.bitmap(context, control) ?: fallback.bitmap(context, control)
}

/** The skins there are, and adding and removing the player's own (<app folder>/touch_skins/<name>/). */
object TouchSkins {
    /** touch_skin= unset: Kenney's art for the button family (Xbox 360 or PlayStation 3 prompts). */
    const val AUTO = ""
    const val KENNEY_XBOX = "kenney_xbox"
    const val KENNEY_PLAYSTATION = "kenney_playstation"
    const val CUSTOM_PREFIX = "custom:"
    const val MANIFEST = "skin.txt"
    const val MAX_ART_PX = 512

    /** Every control a skin can draw. */
    val CONTROLS = listOf("a", "b", "x", "y", "lb", "rb", "lt", "rt", "back", "start", "ls", "rs")

    fun folder(context: Context) = File(AppFolders(context).root, "touch_skins")

    /** The player's skins, by name. */
    fun installed(context: Context): List<CustomTouchSkin> =
        (folder(context).listFiles() ?: emptyArray()).filter { it.isDirectory }
            .map(::CustomTouchSkin).filter { it.controls().isNotEmpty() }
            .sortedBy { it.name(context).lowercase() }

    /** The family's own: the default for its prompts. */
    fun default(style: PadStyle): TouchSkin = KenneyTouchSkin(style)

    /** The skin touch_skin= picks; one gone missing is the family's default. */
    fun of(context: Context, config: LauncherConfig): TouchSkin {
        val style = PadStyle.of(config)
        val default = default(style)
        return when (val id = config["touch_skin"].orEmpty()) {
            AUTO -> default
            KENNEY_XBOX -> KenneyTouchSkin(PadStyle.XboxPadStyle)
            KENNEY_PLAYSTATION -> KenneyTouchSkin(PadStyle.PlayStationPadStyle)
            else -> if (id.startsWith(CUSTOM_PREFIX)) {
                File(folder(context), id.removePrefix(CUSTOM_PREFIX)).takeIf { it.isDirectory }
                    ?.let { FallbackTouchSkin(CustomTouchSkin(it), default) } ?: default
            } else default
        }
    }

    class ImportError(val reason: Int) : Exception()

    /**
     * Adds a skin from a .zip: its PNGs (and skin.txt), from the top or the
     * one folder they're in. Named after skin.txt's name=, else the file.
     * Throws ImportError (a string id) when it holds no control's art.
     */
    fun import(context: Context, uri: Uri, fileName: String?): CustomTouchSkin {
        val staging = File(folder(context), ".import").apply { deleteRecursively(); mkdirs() }
        try {
            var total = 0L
            context.contentResolver.openInputStream(uri)?.use { input ->
                ZipInputStream(input.buffered()).use { zip ->
                    while (true) {
                        val entry = zip.nextEntry ?: break
                        if (entry.isDirectory) continue
                        val name = entry.name.substringAfterLast('/').substringAfterLast('\\')
                        val lower = name.lowercase()
                        if (name.startsWith(".") || !(lower.endsWith(".png") || lower == MANIFEST)) continue
                        // Kept apart by folder: a pack with Default/ and Double/ keeps the first of each name.
                        val out = File(staging, lower)
                        if (out.exists()) continue
                        out.outputStream().use { o ->
                            val buffer = ByteArray(64 * 1024)
                            while (true) {
                                val n = zip.read(buffer)
                                if (n < 0) break
                                total += n
                                if (total > MAX_IMPORT_BYTES) throw ImportError(R.string.touch_skin_too_big)
                                o.write(buffer, 0, n)
                            }
                        }
                    }
                }
            } ?: throw ImportError(R.string.touch_skin_unreadable)
            // skin.txt's entries were written for the names as they were: lower-cased like the files.
            File(staging, MANIFEST).takeIf { it.isFile }?.let { m ->
                m.writeText(m.readLines().joinToString("\n") { line ->
                    val eq = line.indexOf('=')
                    if (eq <= 0 || line.substring(0, eq).trim().lowercase() == "name") line
                    else line.substring(0, eq) + "=" + line.substring(eq + 1).trim().lowercase()
                })
            }
            val probe = CustomTouchSkin(staging)
            if (probe.controls().isEmpty()) throw ImportError(R.string.touch_skin_empty)
            val base = probe.name(context).takeIf { it != staging.name }
                ?: fileName?.substringBeforeLast('.') ?: "skin"
            val safe = base.replace(Regex("[^A-Za-z0-9 ._-]"), "_").trim().trim('.').ifEmpty { "skin" }.take(48)
            var target = File(folder(context), safe)
            var n = 2
            while (target.exists()) target = File(folder(context), "$safe ($n)").also { n++ }
            if (!staging.renameTo(target)) {
                staging.copyRecursively(target, overwrite = true)
            }
            return CustomTouchSkin(target)
        } catch (e: ImportError) {
            throw e
        } catch (e: java.util.zip.ZipException) {
            throw ImportError(R.string.touch_skin_not_zip)
        } catch (e: java.io.IOException) {
            throw ImportError(R.string.touch_skin_unreadable)
        } finally {
            staging.deleteRecursively()
        }
    }

    fun delete(skin: CustomTouchSkin) {
        skin.folder.deleteRecursively()
    }

    private const val MAX_IMPORT_BYTES = 64L * 1024 * 1024
}
