package org.asurawrath.recompiled.launcher

import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.storage.AppFolders

/**
 * A fan translation shipped with the app (src/ui/translation.h): its
 * launcher.cfg language=, its folder under assets/translations, its name in
 * the language list (and the launcher's own language with it), the game files
 * it translates and its credit. One object each; [of] finds one.
 */
open class Translation(
    val language: Int,
    val folder: String,
    val name: String,
    val locale: String,
    /** The Coalesced_<code>.bin it replaces: the files it was made from. */
    val gameFiles: String,
    val credit: Int,
) {
    /** The game's text as the launcher shows it. */
    open fun text(s: String): String = s

    companion object {
        val PT_BR = Translation(AppFolders.LANGUAGE_PT_BR, "pt-BR", "Português (Brasil) - joao13", "pt-BR",
            "ESN", R.string.language_credit_ptbr)  // the Spanish files, translated
        val PT_BR_HAND = Translation(AppFolders.LANGUAGE_PT_BR_HAND, "pt-BR-hand",
            "Português (Brasil) - tradução própria", "pt-BR", "ESN", R.string.language_credit_ptbr_hand)
        /** Draws Cyrillic with the game's Latin-1 glyphs: shown as Unicode (RussianText). */
        val RU: Translation = object : Translation(AppFolders.LANGUAGE_RU, "ru", "Русский - void2012", "ru",
            "INT", R.string.language_credit_ru) {  // the English files, translated
            override fun text(s: String) = RussianText.decode(s)
        }

        /** In the language list's order. */
        val ALL = listOf(PT_BR, PT_BR_HAND, RU)

        fun of(language: Int): Translation? = ALL.firstOrNull { it.language == language }
    }
}
