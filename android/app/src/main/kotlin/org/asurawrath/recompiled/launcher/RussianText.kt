package org.asurawrath.recompiled.launcher

/**
 * The Russian translation (assets/translations/ru, tools/make_ru_pack.py)
 * draws Cyrillic with the game's Latin-1 glyphs redrawn: its text as Unicode
 * for the launcher (as src/ui/translation.cpp TranslationText).
 */
object RussianText {
    private val letters: Map<Char, Char> = mapOf(
        'È' to 'Б', 'É' to 'Г', 'Ä' to 'Д', 'Æ' to 'Ж', 'Ü' to 'И', 'Û' to 'Й',
        'À' to 'Л', 'Á' to 'П', 'Ý' to 'У', 'Ô' to 'Ф', 'Ù' to 'Ц', 'Ú' to 'Ч',
        'Ã' to 'Ш', 'Å' to 'Ы', 'Ê' to 'Ь', 'Ë' to 'Э', 'Ó' to 'Ю', 'Â' to 'Я',
        'à' to 'а', 'á' to 'б', 'â' to 'в', 'ã' to 'г', 'ä' to 'д', 'æ' to 'ж',
        'ð' to 'з', 'è' to 'и', 'é' to 'й', 'ê' to 'к', 'ë' to 'л', 'Ð' to 'м',
        'ò' to 'н', 'ó' to 'п', 'ô' to 'т', 'Ç' to 'ф', 'ù' to 'ц', 'ú' to 'ч',
        'Õ' to 'ш', 'õ' to 'ъ', 'Ñ' to 'ы', 'å' to 'ь', 'ç' to 'э', 'Ö' to 'ю',
        'ö' to 'я',
    )
    // Latin letters drawn as their Cyrillic lookalikes.
    private val lookalikes: Map<Char, Char> = "ABCEHKMOPTXacepoxy".zip("АВСЕНКМОРТХасерохy".replace('y', 'у')).toMap()

    fun decode(text: String): String {
        if (text.none { it in letters }) return text
        // Word by word: one whose Latin letters are all lookalikes is Russian.
        return Regex("\\s+|\\S+").findAll(text).joinToString("") { m ->
            val word = m.value
            val russian = word.all { !(it in 'A'..'Z' || it in 'a'..'z') || it in lookalikes }
            buildString {
                word.forEachIndexed { i, c ->
                    append(
                        letters[c]
                            ?: (if (russian) lookalikes[c] else null)
                            ?: (if (c == '3' && i + 1 < word.length && word[i + 1] in letters) 'З' else c)
                    )
                }
            }
        }
    }
}
