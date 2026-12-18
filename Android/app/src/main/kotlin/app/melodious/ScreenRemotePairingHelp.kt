package app.melodious

/**
 * What a remote with a screen needs after it pairs with the hub, with no
 * Logitech cloud. Shown from Settings on Android; the web and desktop apps
 * show the same steps next to their pairing windows (issue #278, #296).
 */
object ScreenRemotePairingHelp {
    /**
     * The order, with what the remote's screen shows at each step (#422,
     * #402, #380). The web app (remotes-model.js CRADLE_SEQUENCE) and the
     * desktop Setup Wizard carry the same text; a web test checks all three.
     */
    val cradleSequence: List<String> = listOf(
        "Pair: hold Menu and Mute for about 5 seconds. The screen says Pairing successful, then Set up remote using Harmony app (or an account conflict message). Both are normal here.",
        "Lift the remote off its charging cradle (or unplug its charger) and wait 5 seconds.",
        "Set it back on the cradle, close to the hub, and leave it awake. About 5 seconds after it feels power it asks the hub for its setup, and the screen shows the sync and its percentage.",
        "Wait for it to finish: the screen then shows your activities. If the percentage stops for more than a few minutes, run Remote setup diagnostics below.",
    )

    val steps: List<String> = cradleSequence + listOf(
        "Nothing after a few minutes? Hold Off for about 15 seconds to restart the remote, then set it back on the charger. Power-cycling the hub first also settles the radio link.",
        "It shows \"An account conflict between your Harmony Remote and hub has been detected\"? Lift it off its cradle, wait 5 seconds and set it back on: on charger power it takes this hub's setup by itself. Only if the conflict stays after a few minutes, factory-reset it: hold Off and Menu together for about 20 seconds until the reset screen, restart it with the 15-second Off hold, pair again (Menu and Mute), then put it on the charger. Melodious does not update remote firmware, so old remote firmware can stop the first sync.",
    )

    /** One line for the settings row. */
    const val SUMMARY: String =
        "Pairing: Menu + Mute. A remote with a screen then needs its cradle: lift it off, wait 5 seconds, set it back on."
}
