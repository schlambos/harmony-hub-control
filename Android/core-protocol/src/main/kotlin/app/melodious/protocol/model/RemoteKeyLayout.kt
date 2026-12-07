package app.melodious.protocol.model

/**
 * The "More keys" layout on the web activity remote (`remote-pad.js`):
 * secondary keys always, a colour row always, and the number pad only when at
 * least one number key is mapped.
 */
object RemoteKeyLayout {
    data class Key(val key: String, val label: String, val mapped: Boolean)

    data class Layout(
        val secondaryKeys: List<Key>,
        val colourKeys: List<Key>,
        val numberKeys: List<Key>,
        val showNumberPad: Boolean,
    )

    val SECONDARY_KEYS: List<Pair<String, String>> = listOf(
        "Guide" to "Guide",
        "Info" to "Info",
        "Dvr" to "DVR",
        "Exit" to "Exit",
    )

    val COLOUR_KEYS: List<Pair<String, String>> = listOf(
        "Red" to "Red",
        "Green" to "Green",
        "Yellow" to "Yellow",
        "Blue" to "Blue",
    )

    /** Same order as the web keypad, including the two keys either side of 0. */
    val NUMBER_KEYS: List<Pair<String, String>> = listOf(
        "Number1" to "1", "Number2" to "2", "Number3" to "3",
        "Number4" to "4", "Number5" to "5", "Number6" to "6",
        "Number7" to "7", "Number8" to "8", "Number9" to "9",
        "NumberPlus" to "–", "Number0" to "0", "NumberEnter" to "Enter",
    )

    private fun key(key: String, label: String, mappedKeys: Set<String>) =
        Key(key, label, key in mappedKeys)

    fun from(mappedKeys: Map<String, ResolvedButtonAction>): Layout {
        val present = mappedKeys.keys
        val numbers = NUMBER_KEYS.map { (key, label) -> key(key, label, present) }
        return Layout(
            secondaryKeys = SECONDARY_KEYS.map { (key, label) -> key(key, label, present) },
            colourKeys = COLOUR_KEYS.map { (key, label) -> key(key, label, present) },
            numberKeys = numbers,
            showNumberPad = numbers.any { it.mapped },
        )
    }
}
