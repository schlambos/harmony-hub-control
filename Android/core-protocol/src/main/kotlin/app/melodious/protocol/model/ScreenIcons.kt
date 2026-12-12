package app.melodious.protocol.model

/**
 * One icon a remote with a screen draws for an on-screen button (#310).
 *
 * The remote ignores ButtonImageKey, ButtonImagePath and ImageId-: the icon comes from
 * ButtonAction.FunctionId- alone, and only for the ids below, which @HGBaum tested on a Harmony
 * Elite (issue #310, 1 to 270). [name] is the description from his redrawn icon set (CC0,
 * `tools/webui-sim/public/icons/screen/icons.json`), whose pictures the app shows; [mark] is the
 * text shown where a picture is missing. The remote draws its own picture.
 */
data class ScreenIcon(
    val id: Int,
    val name: String,
    val mark: String,
    val tint: String? = null,
    /** The command that carries this FunctionId on a hub, where the icon set names one. */
    val command: String = "",
)

object ScreenIcons {
    /** The largest FunctionId the picker offers; the hub refuses anything above it. */
    const val MAX = 300

    val ALL: List<ScreenIcon> = listOf(
        ScreenIcon(32, "Letter A in a box", "A"),
        ScreenIcon(33, "Plus sign", "+"),
        ScreenIcon(36, "Crop frame (aspect ratio)", "AR"),
        ScreenIcon(37, "Headphones", "HP", command = "Audio"),
        ScreenIcon(38, "Letter B in a box", "B"),
        ScreenIcon(39, "Circular arrow, counter-clockwise", "BACK", command = "Back"),
        ScreenIcon(40, "Blue square (colour key)", "KEY", tint = "blue", command = "Blue"),
        ScreenIcon(41, "Open book with bookmark", "BOOK"),
        ScreenIcon(42, "Large sun (brighter)", "SUN"),
        ScreenIcon(43, "Small sun (dimmer)", "sun"),
        ScreenIcon(44, "Document with magnifier", "DOC"),
        ScreenIcon(49, "Letter C in a box", "C"),
        ScreenIcon(53, "Red ring (record)", "REC", tint = "red"),
        ScreenIcon(57, "X in a blue circle (cancel)", "X", tint = "blue"),
        ScreenIcon(58, "Letter D in a box", "D"),
        ScreenIcon(62, "Chevron down", "v", command = "DirectionDown"),
        ScreenIcon(63, "Chevron left", "<", command = "DirectionLeft"),
        ScreenIcon(64, "Chevron right", ">", command = "DirectionRight"),
        ScreenIcon(65, "Chevron up", "^", command = "DirectionUp"),
        ScreenIcon(66, "Disc in a square", "DISC"),
        ScreenIcon(67, "Disc in a square, badge 1", "D1"),
        ScreenIcon(68, "Disc in a square, badge 2", "D2"),
        ScreenIcon(69, "Disc in a square, badge 3", "D3"),
        ScreenIcon(70, "Disc in a square, badge 4", "D4"),
        ScreenIcon(71, "Disc in a square, badge 5", "D5"),
        ScreenIcon(72, "Disc in a square, badge 6", "D6"),
        ScreenIcon(74, "Eject", "EJECT", command = "Eject"),
        ScreenIcon(75, "Arrow leaving a door (exit)", "EXIT", command = "Exit"),
        ScreenIcon(76, "Fast forward", ">>", command = "FastForward"),
        ScreenIcon(77, "Star", "*"),
        ScreenIcon(80, "Bar with arrowhead (frame step)", ">|"),
        ScreenIcon(83, "Green square (colour key)", "KEY", tint = "green", command = "Green"),
        ScreenIcon(85, "i in a circle", "i", command = "Info"),
        ScreenIcon(88, "TV set labelled TV", "TV"),
        ScreenIcon(89, "Windows logo in a circle (Media Center)", "MC"),
        ScreenIcon(90, "Sheet with lines (menu)", "MENU", command = "Menu"),
        ScreenIcon(91, "Speaker crossed out (mute)", "MUTE", command = "Mute"),
        ScreenIcon(92, "Music note", "NOTE"),
        ScreenIcon(93, "Stack of pictures", "PICS"),
        ScreenIcon(94, "Radio", "RADIO"),
        ScreenIcon(96, "Film strip", "FILM"),
        ScreenIcon(101, "Play triangle in a circle", ">"),
        ScreenIcon(104, "Chevron down (second style)", "v"),
        ScreenIcon(105, "Chevron up (second style)", "^"),
        ScreenIcon(106, "Pause", "||", command = "Pause"),
        ScreenIcon(112, "Picture-in-picture", "PIP"),
        ScreenIcon(113, "Play", ">", command = "Play"),
        ScreenIcon(114, "Power symbol on red circle", "PWR", tint = "red", command = "PowerOff"),
        ScreenIcon(115, "Power symbol on green circle", "PWR", tint = "green", command = "PowerOn"),
        ScreenIcon(116, "Power symbol, white", "PWR", command = "PowerToggle"),
        ScreenIcon(125, "Red dot (record)", "REC", tint = "red", command = "Record"),
        ScreenIcon(127, "Red square (colour key)", "KEY", tint = "red", command = "Red"),
        ScreenIcon(128, "Repeat loop", "RPT", command = "Repeat"),
        ScreenIcon(130, "Circular arrow, counter-clockwise (return)", "BACK", command = "Return"),
        ScreenIcon(131, "Double chevron left (rewind)", "<<", command = "Rewind"),
        ScreenIcon(135, "Magnifier in a circle", "FIND", command = "Search"),
        ScreenIcon(141, "Shuffle", "SHUF", command = "Shuffle"),
        ScreenIcon(142, "Four arrows outwards (fullscreen/zoom)", "FULL"),
        ScreenIcon(143, "Bar + double chevron left (skip back)", "|<<", command = "SkipBackward"),
        ScreenIcon(144, "Double chevron right + bar (skip forward)", ">>|", command = "SkipForward"),
        ScreenIcon(145, "Crescent moon", "MOON", command = "Sleep"),
        ScreenIcon(147, "Purple square outline (PlayStation square)", "SQ", tint = "purple"),
        ScreenIcon(149, "Speech bubble with lines (subtitle)", "SUB", command = "Subtitle"),
        ScreenIcon(150, "Screen with colour bars (teletext)", "TXT", command = "Teletext"),
        ScreenIcon(158, "Thumbs down", "TD"),
        ScreenIcon(159, "Thumbs up", "TU"),
        ScreenIcon(160, "Stopwatch", "TIME"),
        ScreenIcon(161, "TV with antennas and face (TiVo)", "TV"),
        ScreenIcon(162, "List with arrow down (tray/download)", "DL"),
        ScreenIcon(163, "Teal triangle in a circle (PlayStation triangle)", "TRI", tint = "teal"),
        ScreenIcon(166, "Speaker, one wave (volume down)", "V-", command = "VolumeDown"),
        ScreenIcon(171, "Speaker, several waves (volume up)", "V+", command = "VolumeUp"),
        ScreenIcon(172, "Yellow square (colour key)", "KEY", tint = "yellow", command = "Yellow"),
        ScreenIcon(173, "Magnifier", "FIND"),
        ScreenIcon(193, "Text 3D", "3D"),
        ScreenIcon(195, "House", "HOME", command = "Home"),
        ScreenIcon(196, "CC in a box", "CC"),
        ScreenIcon(197, "List with music note (playlist)", "LIST"),
        ScreenIcon(200, "Calendar with clock", "CAL"),
        ScreenIcon(201, "Wrench", "TOOL"),
        ScreenIcon(203, "Xbox logo", "XB"),
        ScreenIcon(204, "PlayStation logo", "PS"),
        ScreenIcon(207, "Globe", "WEB"),
        ScreenIcon(209, "Two gears", "SET"),
        ScreenIcon(212, "Clapperboard with play", "CLIP"),
        ScreenIcon(215, "Clapperboard and music notes", "NOTE"),
        ScreenIcon(223, "Green handset (answer)", "CALL", tint = "green"),
        ScreenIcon(225, "Red handset (hang up)", "END", tint = "red"),
        ScreenIcon(226, "Magnifier with plus (zoom in)", "Z+"),
        ScreenIcon(227, "Magnifier with minus (zoom out)", "Z-"),
        ScreenIcon(259, "Number 1 in a circle", "1"),
        ScreenIcon(260, "Number 2 in a circle", "2"),
        ScreenIcon(261, "Plus sign in a circle", "+"),
        ScreenIcon(262, "Minus sign in a circle", "-"),
        ScreenIcon(267, "Letter X in a circle (game controller)", "X"),
        ScreenIcon(268, "Letter Y in a circle (game controller)", "Y"),
        ScreenIcon(269, "Letter A in a circle (game controller)", "A"),
        ScreenIcon(270, "Letter B in a circle (game controller)", "B"),
    )

    private val byId = ALL.associateBy { it.id }

    /** The icon the remote draws for a FunctionId, or null when it has none. */
    fun byId(id: Int): ScreenIcon? = byId[id]

    /** A FunctionId the picker offers: an integer from 0 to [MAX]. */
    fun clean(value: Int): Int = value.coerceIn(0, MAX)

    /** The icons whose id, description or command name matches a search. */
    fun search(query: String): List<ScreenIcon> {
        val q = query.trim().lowercase()
        if (q.isEmpty()) return ALL
        return ALL.filter {
            it.id.toString().contains(q) || it.name.lowercase().contains(q) || it.command.lowercase().contains(q)
        }
    }
}
