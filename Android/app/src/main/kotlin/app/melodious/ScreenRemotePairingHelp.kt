package app.melodious

/**
 * What a remote with a screen needs after it pairs with the hub, with no
 * Logitech cloud. Shown from Settings on Android; the web and desktop apps
 * show the same steps next to their pairing windows (issue #278, #296).
 */
object ScreenRemotePairingHelp {
    val steps: List<String> = listOf(
        "The remote shows \"Set up remote using Harmony app\" after pairing. Without Logitech's cloud that is normal: the remote takes its setup from the hub.",
        "Set the remote on its charging cradle or wall charger, close to the hub, and leave it awake. About five seconds after it goes on power it asks the hub for its setup and syncs. Pairing while it already sits on the charger is not enough: lift it off, then set it back so it sees power arrive.",
        "Nothing after a few minutes? Hold Off for about 15 seconds to restart the remote, then set it back on the charger. Power-cycling the hub first also settles the radio link.",
        "Still stuck? The remote is usually holding another hub's setup, or it shows \"An account conflict between your Harmony Remote and hub has been detected\". Factory-reset it: hold Off and Menu together for about 20 seconds until the reset screen, restart it with the 15-second Off hold, pair again (Menu and Mute), then put it on the charger. Melodious does not update remote firmware, so old remote firmware can stop the first sync.",
    )

    /** One line for the settings row. */
    const val SUMMARY: String =
        "Pairing: Menu + Mute. After pairing a remote with a screen, set it on its cradle to sync."
}
