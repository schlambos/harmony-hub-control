package app.melodious.protocol.model

/**
 * Friendly hub names. The word list and generator are kept identical to the
 * desktop app's hub-names.js; HubNamesTest compares them.
 */
object HubNames {
    val ADJECTIVES = listOf(
        "amber",
        "brave",
        "calm",
        "clever",
        "cozy",
        "crisp",
        "dancing",
        "eager",
        "fancy",
        "gentle",
        "glad",
        "happy",
        "jolly",
        "kind",
        "lively",
        "lucky",
        "mellow",
        "merry",
        "nimble",
        "noble",
        "peppy",
        "proud",
        "quiet",
        "sunny",
        "swift",
    )

    val NOUNS = listOf(
        "acorn",
        "apple",
        "badger",
        "bear",
        "beaver",
        "berry",
        "bison",
        "bunny",
        "cedar",
        "cloud",
        "clover",
        "comet",
        "coral",
        "coyote",
        "cricket",
        "daisy",
        "dolphin",
        "eagle",
        "ember",
        "falcon",
        "fern",
        "finch",
        "forest",
        "fox",
        "gorilla",
    )

    val NAME_PATTERN = Regex("^[a-z]+_[a-z]+$")

    fun namesEqual(a: String?, b: String?): Boolean =
        a?.trim()?.lowercase() == b?.trim()?.lowercase()

    fun isNameTaken(name: String, existing: List<String>, exceptName: String = ""): Boolean =
        existing.any { !namesEqual(it, exceptName) && namesEqual(it, name) }

    fun normalize(value: String?): String {
        val name = value?.trim().orEmpty()
        if (name.isEmpty()) return ""
        require(name.length <= 40 && name.none { it < ' ' || it == '\u007f' }) {
            "Hub name must be 1 to 40 printable characters"
        }
        return name
    }

    fun randomName(random: kotlin.random.Random = kotlin.random.Random.Default): String =
        "${ADJECTIVES[random.nextInt(ADJECTIVES.size)]}_${NOUNS[random.nextInt(NOUNS.size)]}"

    /**
     * A random friendly name that is not in [existing]. Falls back to walking
     * every combination so uniqueness is guaranteed, then a numbered name.
     */
    fun generateUniqueName(
        existing: List<String>,
        random: kotlin.random.Random = kotlin.random.Random.Default,
    ): String {
        repeat(ADJECTIVES.size * NOUNS.size * 2) {
            val candidate = randomName(random)
            if (!isNameTaken(candidate, existing)) return candidate
        }
        for (adjective in ADJECTIVES) {
            for (noun in NOUNS) {
                val candidate = "${adjective}_$noun"
                if (!isNameTaken(candidate, existing)) return candidate
            }
        }
        var suffix = 2
        while (isNameTaken("hub_$suffix", existing)) suffix++
        return "hub_$suffix"
    }
}