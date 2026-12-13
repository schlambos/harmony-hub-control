package app.melodious.protocol.model

import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull

/** What an action tile runs: one command of one device. */
data class FavoriteAction(val deviceId: String, val command: String)

/**
 * One favorite as the editor holds it. [station] is "" for a new one; [image] and [logo] are the
 * stored logo's file and name ("" for none); [upload] is a PNG data URL chosen here and not saved
 * yet. With an [action] it is an action tile (#310): choosing it on the remote runs that device
 * command instead of tuning.
 */
data class Favorite(
    val key: String,
    val number: String = "",
    val name: String = "",
    val station: String = "",
    val image: String = "",
    val logo: String = "",
    val upload: String = "",
    val action: FavoriteAction? = null,
)

/** The hub's answer for a device's favorites (`GET /api/favorites`). */
data class FavoritesReply(
    val exists: Boolean,
    val canCreate: Boolean,
    val reason: String,
    val etag: String,
    val max: Int,
    /** The hub runs action tiles, so the app may offer them. */
    val actionTiles: Boolean,
    val positions: List<Favorite>,
)

/**
 * Favorite channels, the part with no screen: the same rules as the web app's
 * `favorites-model.js`. A screen remote lists, in an activity that changes channels, that
 * device's favorites; choosing one sends its number.
 */
object Favorites {
    const val NAME_MAX_BYTES = 64
    const val NUMBER_MAX = 8
    const val ACTION_COMMAND_MAX_BYTES = 64

    /** Where action tiles' numbers start: above any channel a tuner has. */
    const val ACTION_NUMBER_START = 900

    /** Roles the stock screen remote shows a favorites grid for. */
    val FAVORITE_ROLES = setOf(
        "ChannelChangingActivityRole", "ControlsRokuActivityRole",
        "ControlsSonosActivityRole", "ControlsSpeakerActivityRole",
    )

    /** Side of the square an uploaded logo is drawn into, in pixels (the web's LOGO_SIZE). */
    const val LOGO_SIZE = 108

    private var nextKey = 1
    private fun key(prefix: String) = synchronized(this) { "$prefix${nextKey++}" }

    private fun JsonObject.text(name: String): String? = (this[name] as? JsonPrimitive)?.contentOrNull

    /** The device an activity changes channels on, or "" when it has none. */
    fun channelDeviceId(activity: HubActivity?): String = favoritesRole(activity)?.second.orEmpty()

    /** The role and device an activity lists favorites for, or null. */
    fun favoritesRole(activity: HubActivity?): Pair<String, String>? {
        val role = activity?.roles?.firstOrNull {
            it.roleType in FAVORITE_ROLES &&
                (it.roleType == "ChannelChangingActivityRole" || it.deviceId.isNotBlank())
        } ?: return null
        return role.roleType to role.deviceId
    }

    /** Names of the other activities that list the same device's favorites. */
    fun sharingActivities(activities: List<HubActivity>, deviceId: String, activityId: String): List<String> =
        activities.filter { it.id != activityId && channelDeviceId(it) == deviceId }.map { it.name }.filter { it.isNotBlank() }

    /**
     * Whether this activity is its device's tuning default (`IsTuningDefault`): the remote shows
     * favorites in every such activity with a favorite role, keyed by activity, and in none
     * without it. Null when the hub doesn't say.
     */
    fun isTuningDefault(snapshot: HubConfigSnapshot?, activityId: String): Boolean? {
        val activity = (snapshot?.activityList?.get("Activities") as? JsonArray).orEmpty()
            .mapNotNull { it as? JsonObject }
            .firstOrNull { it.text("Id-") == activityId } ?: return null
        return (activity["IsTuningDefault"] as? JsonPrimitive)?.booleanOrNull
    }

    /**
     * The one hint about where the remote shows these favorites, for every role: the same words
     * as the web app's `favoritesRemoteHint`. Stock (`appscommon/favoritesmanager.lua`
     * `updateInfoFromActivity`, shared by the Touch/Ultimate and Elite skins): every activity
     * with `IsTuningDefault` and a favorite role gets favorites — several can, one per device —
     * and one without it gets none, whatever its role. [tuningDefault] is null when the hub
     * doesn't say. An IP device's list keeps the apps/channels the device reports, so removing
     * one here only hides it until a refresh; that is said either way.
     */
    fun remoteHint(activityName: String, deviceName: String, ipFavorites: Boolean, tuningDefault: Boolean?): String {
        val lead = when (tuningDefault) {
            true -> "The remote shows these favorites in this activity because it is the default activity for $deviceName."
            false -> "The remote won't show these favorites in \u201c$activityName\u201d because it isn't the default activity for $deviceName."
            null -> "The remote shows favorites in an activity that is the default activity for its device."
        }
        return if (ipFavorites) {
            lead + " Their order, names and which ones are shown are saved on the hub. Apps and channels " +
                "the device reports stay in its list, so a refresh brings back any you remove here."
        } else lead
    }

    fun newFavorite(): Favorite = Favorite(key = key("n"))

    /** A new action tile for this list: it has its number, and no device or command yet. */
    fun newActionTile(list: List<Favorite>): Favorite =
        Favorite(key = key("n"), number = nextActionNumber(list), action = FavoriteAction("", ""))

    /** The lowest number from [ACTION_NUMBER_START] up that no favorite in the list uses. */
    fun nextActionNumber(list: List<Favorite>): String {
        val used = list.map { it.number.trim() }.toSet()
        var number = ACTION_NUMBER_START
        while (number.toString() in used) number += 1
        return number.toString()
    }

    /** A stored action, or null when it isn't one. */
    fun cleanAction(value: Any?): FavoriteAction? {
        val obj = value as? JsonObject ?: return null
        val deviceId = obj.text("deviceId")?.takeIf { Regex("^[0-9]{1,12}$").matches(it) } ?: return null
        val command = (obj["command"] as? JsonPrimitive)?.takeIf { it.isString }?.content?.takeIf { it.isNotEmpty() } ?: return null
        return FavoriteAction(deviceId, command)
    }

    fun fromReply(reply: JsonObject): FavoritesReply {
        val positions = (reply["positions"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }.map { p ->
            val logo = p.text("logo").orEmpty()
            Favorite(
                key = key("s"),
                number = p.text("number").orEmpty(),
                name = p.text("name").orEmpty(),
                station = p.text("station").orEmpty(),
                image = if (logo.isNotEmpty()) p.text("image").orEmpty() else "",
                logo = logo,
                action = cleanAction(p["action"]),
            )
        }
        return FavoritesReply(
            exists = (reply["exists"] as? JsonPrimitive)?.booleanOrNull ?: false,
            canCreate = (reply["canCreate"] as? JsonPrimitive)?.booleanOrNull ?: false,
            reason = reply.text("reason").orEmpty(),
            etag = (reply["etag"] as? JsonPrimitive)?.takeIf { it.isString }?.content.orEmpty(),
            max = (reply["max"] as? JsonPrimitive)?.intOrNull ?: 64,
            actionTiles = (reply["actionTiles"] as? JsonPrimitive)?.booleanOrNull == true,
            positions = positions,
        )
    }

    private fun hasControl(text: String) = text.any { it.code < 0x20 || it.code == 0x7f }

    /**
     * Why a favorite can't be saved, by field ("number", "name", "action"), in the hub's own
     * terms; empty when it can. With [others] (the rest of the list), an action tile is also
     * checked for a number no other favorite uses.
     */
    fun errors(favorite: Favorite, others: List<Favorite> = emptyList()): Map<String, String> {
        val errors = LinkedHashMap<String, String>()
        val n = favorite.number.trim()
        when {
            n.isEmpty() -> errors["number"] = "Enter the channel number."
            !Regex("^[0-9.-]+$").matches(n) -> errors["number"] = "Only digits, “.” and “-”."
            n.length > NUMBER_MAX -> errors["number"] = "At most $NUMBER_MAX characters."
        }
        val text = favorite.name.trim()
        when {
            text.isEmpty() -> errors["name"] = "Enter a name."
            text.toByteArray(Charsets.UTF_8).size > NAME_MAX_BYTES -> errors["name"] = "That name is too long."
            hasControl(text) -> errors["name"] = "Use plain text only."
        }
        favorite.action?.let { action ->
            when {
                !Regex("^[0-9]{1,12}$").matches(action.deviceId) || action.command.isEmpty() ->
                    errors["action"] = "Pick a device and a command."
                action.command.toByteArray(Charsets.UTF_8).size > ACTION_COMMAND_MAX_BYTES || hasControl(action.command) ->
                    errors["action"] = "That command's name is too long for a tile."
            }
        }
        // The remote finds a tile by its number, so a tile and another favorite can't share one.
        if ("number" !in errors && others.any { it.number.trim() == n && (favorite.action != null || it.action != null) }) {
            errors["number"] = if (favorite.action != null) "Another favorite uses this number. A tile needs one of its own."
            else "An action tile uses this number."
        }
        return errors
    }

    /** The list with the entry at [index] moved by [step] (-1 up, 1 down). */
    fun move(list: List<Favorite>, index: Int, step: Int): List<Favorite> {
        val to = index + step
        if (index !in list.indices || to !in list.indices) return list
        return list.toMutableList().apply { add(to, removeAt(index)) }
    }

    /** What only the hub's part of a list looks like; two lists that match have nothing to save. */
    fun signature(list: List<Favorite>): String = list.joinToString("\u0001") { f ->
        listOf(
            f.station, f.number.trim(), f.name.trim(),
            if (f.upload.isNotEmpty()) "new:${f.upload.length}:${f.upload.takeLast(24)}" else f.image,
            f.action?.let { "${it.deviceId}\u0002${it.command}" }.orEmpty(),
        ).joinToString("\u0003")
    }

    /**
     * The `POST /api/favorites` body for an edited list. Uploaded logos travel once in `logos`;
     * an entry names its own by place. An action tile carries its `action`; a channel says
     * `action: null`, so a tile turned back into a channel loses its action.
     */
    fun saveBody(deviceId: String, etag: String, list: List<Favorite>): JsonObject {
        val logos = ArrayList<JsonPrimitive>()
        val positions = list.map { f ->
            JsonObject(
                buildMap {
                    put("number", JsonPrimitive(f.number.trim()))
                    put("name", JsonPrimitive(f.name.trim()))
                    if (f.station.isNotEmpty()) put("station", JsonPrimitive(f.station))
                    put(
                        "action",
                        f.action?.let {
                            JsonObject(mapOf("deviceId" to JsonPrimitive(it.deviceId), "command" to JsonPrimitive(it.command)))
                        } ?: JsonNull,
                    )
                    if (f.upload.isNotEmpty()) {
                        put("logo", JsonPrimitive(logos.size))
                        logos += JsonPrimitive(f.upload)
                    } else if (f.image.isNotEmpty()) {
                        put("image", JsonPrimitive(f.image))
                    }
                },
            )
        }
        return JsonObject(
            buildMap {
                put("deviceId", JsonPrimitive(deviceId))
                put("positions", JsonArray(positions))
                if (etag.isNotEmpty()) put("etag", JsonPrimitive(etag))
                if (logos.isNotEmpty()) put("logos", JsonArray(logos))
            },
        )
    }

    /** Where a [width] x [height] picture goes in a [size] square: as large as fits, centred, nothing cropped. */
    fun fitRect(width: Int, height: Int, size: Int = LOGO_SIZE): IntArray {
        if (width <= 0 || height <= 0) return intArrayOf(0, 0, size, size)
        val scale = minOf(size.toDouble() / width, size.toDouble() / height)
        val w = maxOf(1, Math.round(width * scale).toInt())
        val h = maxOf(1, Math.round(height * scale).toInt())
        return intArrayOf(Math.round((size - w) / 2.0).toInt(), Math.round((size - h) / 2.0).toInt(), w, h)
    }

    /** What a tile does, in words. */
    fun tileSummary(action: FavoriteAction, deviceName: String?): String =
        if (action.deviceId.isEmpty() || action.command.isEmpty()) "Action tile · nothing picked yet"
        else "Runs ${deviceName ?: "a device that's gone"} · ${action.command}"
}
