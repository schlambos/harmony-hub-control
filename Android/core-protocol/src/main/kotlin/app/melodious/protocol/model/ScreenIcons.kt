package app.melodious.protocol.model

/**
 * One icon a remote with a screen draws for an on-screen button (#310).
 *
 * The remote ignores ButtonImageKey, ButtonImagePath and ImageId-: the icon comes from
 * ButtonAction.FunctionId- alone, and only for the ids below, which @HGBaum tested on a Harmony
 * Elite (issue #310, 1 to 270). [mark] is our own preview of it; the remote draws its own picture.
 */
data class ScreenIcon(val id: Int, val name: String, val mark: String, val tint: String? = null)

object ScreenIcons {
    /** The largest FunctionId the picker offers; the hub refuses anything above it. */
    const val MAX = 300

    val ALL: List<ScreenIcon> = listOf(
        ScreenIcon(32, "Letter A in a box", "A"),
        ScreenIcon(33, "Plus sign", "+"),
        ScreenIcon(36, "Aspect ratio", "AR"),
        ScreenIcon(37, "Headphones", "HP"),
        ScreenIcon(38, "Letter B in a box", "B"),
        ScreenIcon(39, "Back", "BACK"),
        ScreenIcon(40, "Blue key", "KEY", tint = "blue"),
        ScreenIcon(41, "Open book", "BOOK"),
        ScreenIcon(42, "Brighter", "SUN"),
        ScreenIcon(43, "Dimmer", "sun"),
        ScreenIcon(44, "Document with magnifier", "DOC"),
        ScreenIcon(49, "Letter C in a box", "C"),
        ScreenIcon(53, "Record ring", "REC", tint = "red"),
        ScreenIcon(57, "Cancel", "X", tint = "blue"),
        ScreenIcon(58, "Letter D in a box", "D"),
        ScreenIcon(62, "Down", "v"),
        ScreenIcon(63, "Left", "<"),
        ScreenIcon(64, "Right", ">"),
        ScreenIcon(65, "Up", "^"),
        ScreenIcon(66, "Disc", "DISC"),
        ScreenIcon(67, "Disc 1", "D1"),
        ScreenIcon(68, "Disc 2", "D2"),
        ScreenIcon(69, "Disc 3", "D3"),
        ScreenIcon(70, "Disc 4", "D4"),
        ScreenIcon(71, "Disc 5", "D5"),
        ScreenIcon(72, "Disc 6", "D6"),
        ScreenIcon(74, "Eject", "EJECT"),
        ScreenIcon(75, "Exit", "EXIT"),
        ScreenIcon(76, "Fast forward", ">>"),
        ScreenIcon(77, "Star", "*"),
        ScreenIcon(80, "Frame step", ">|"),
        ScreenIcon(83, "Green key", "KEY", tint = "green"),
        ScreenIcon(85, "Info", "i"),
        ScreenIcon(88, "TV", "TV"),
        ScreenIcon(89, "Media Center", "MC"),
        ScreenIcon(90, "Menu", "MENU"),
        ScreenIcon(91, "Mute", "MUTE"),
        ScreenIcon(92, "Music note", "NOTE"),
        ScreenIcon(93, "Pictures", "PICS"),
        ScreenIcon(94, "Radio", "RADIO"),
        ScreenIcon(96, "Film strip", "FILM"),
        ScreenIcon(101, "Play in a circle", ">"),
        ScreenIcon(104, "Down (second style)", "v"),
        ScreenIcon(105, "Up (second style)", "^"),
        ScreenIcon(106, "Pause", "||"),
        ScreenIcon(112, "Picture in picture", "PIP"),
        ScreenIcon(113, "Play", ">"),
        ScreenIcon(114, "Power off", "PWR", tint = "red"),
        ScreenIcon(115, "Power on", "PWR", tint = "green"),
        ScreenIcon(116, "Power", "PWR"),
        ScreenIcon(125, "Record", "REC", tint = "red"),
        ScreenIcon(127, "Red key", "KEY", tint = "red"),
        ScreenIcon(128, "Repeat", "RPT"),
        ScreenIcon(130, "Return", "BACK"),
        ScreenIcon(131, "Rewind", "<<"),
        ScreenIcon(135, "Search", "FIND"),
        ScreenIcon(141, "Shuffle", "SHUF"),
        ScreenIcon(142, "Full screen", "FULL"),
        ScreenIcon(143, "Skip back", "|<<"),
        ScreenIcon(144, "Skip forward", ">>|"),
        ScreenIcon(145, "Sleep", "MOON"),
        ScreenIcon(147, "Game square", "SQ", tint = "purple"),
        ScreenIcon(149, "Subtitle", "SUB"),
        ScreenIcon(150, "Teletext", "TXT"),
        ScreenIcon(158, "Thumbs down", "TD"),
        ScreenIcon(159, "Thumbs up", "TU"),
        ScreenIcon(160, "Stopwatch", "TIME"),
        ScreenIcon(161, "TV with antennas", "TV"),
        ScreenIcon(162, "Download", "DL"),
        ScreenIcon(163, "Game triangle", "TRI", tint = "teal"),
        ScreenIcon(166, "Volume down", "V-"),
        ScreenIcon(171, "Volume up", "V+"),
        ScreenIcon(172, "Yellow key", "KEY", tint = "yellow"),
        ScreenIcon(173, "Magnifier", "FIND"),
        ScreenIcon(193, "3D", "3D"),
        ScreenIcon(195, "Home", "HOME"),
        ScreenIcon(196, "Closed captions", "CC"),
        ScreenIcon(197, "Playlist", "LIST"),
        ScreenIcon(200, "Calendar with clock", "CAL"),
        ScreenIcon(201, "Wrench", "TOOL"),
        ScreenIcon(203, "Xbox", "XB"),
        ScreenIcon(204, "PlayStation", "PS"),
        ScreenIcon(207, "Globe", "WEB"),
        ScreenIcon(209, "Settings", "SET"),
        ScreenIcon(212, "Clapperboard", "CLIP"),
        ScreenIcon(215, "Music with rays", "NOTE"),
        ScreenIcon(223, "Answer", "CALL", tint = "green"),
        ScreenIcon(225, "Hang up", "END", tint = "red"),
        ScreenIcon(226, "Zoom in", "Z+"),
        ScreenIcon(227, "Zoom out", "Z-"),
        ScreenIcon(259, "Number 1 in a circle", "1"),
        ScreenIcon(260, "Number 2 in a circle", "2"),
        ScreenIcon(261, "Plus in a circle", "+"),
        ScreenIcon(262, "Minus in a circle", "-"),
        ScreenIcon(267, "Game X", "X"),
        ScreenIcon(268, "Game Y", "Y"),
        ScreenIcon(269, "Game A", "A"),
        ScreenIcon(270, "Game B", "B"),
    )

    private val byId = ALL.associateBy { it.id }

    /** The icon the remote draws for a FunctionId, or null when it has none. */
    fun byId(id: Int): ScreenIcon? = byId[id]

    /** A FunctionId the picker offers: an integer from 0 to [MAX]. */
    fun clean(value: Int): Int = value.coerceIn(0, MAX)

    /** The icons whose id or name matches a search. */
    fun search(query: String): List<ScreenIcon> {
        val q = query.trim().lowercase()
        if (q.isEmpty()) return ALL
        return ALL.filter { it.id.toString().contains(q) || it.name.lowercase().contains(q) }
    }
}
