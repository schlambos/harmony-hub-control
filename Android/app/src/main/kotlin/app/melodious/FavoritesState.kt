package app.melodious

import app.melodious.protocol.model.Favorite
import app.melodious.protocol.model.Favorites
import app.melodious.protocol.model.FavoritesReply

/**
 * The favorite channels editor for one activity. [deviceId] is the device the activity changes
 * channels on; [reply] the hub's last answer and [list] the list being edited. [blocked] says why
 * there is nothing to edit.
 */
data class FavoritesUiState(
    val activityId: String,
    val deviceId: String,
    val loading: Boolean = false,
    val reply: FavoritesReply? = null,
    val list: List<Favorite> = emptyList(),
    /** `Favorites.signature` of the hub's list. */
    val saved: String = "",
    val saving: Boolean = false,
    val blocked: String? = null,
) {
    val dirty: Boolean get() = blocked == null && reply != null && Favorites.signature(list) != saved

    val max: Int get() = reply?.max ?: 64

    /** The hub's answer becomes the list being edited. */
    fun loaded(answer: FavoritesReply): FavoritesUiState = copy(
        loading = false,
        saving = false,
        blocked = null,
        reply = answer,
        list = answer.positions,
        saved = Favorites.signature(answer.positions),
    )

    companion object {
        const val NO_DEVICE =
            "This activity doesn't change channels. The remote lists favorite channels only in an activity " +
                "that has a device for changing channels. Edit the activity to choose one."
        const val OLD_HUB = "The hub's software is older than this app. Update the hub to edit favorite channels."
    }
}
