package app.melodious.protocol.rest

import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive

/**
 * Night mode for the hub's front light (#279). With the Linux 6.18 kernel's light driver the
 * hub keeps the light dark except for red errors, the pairing blink and factory mode. 3.0 is
 * Linux 6.18 only, so the apps no longer show a kernel-gated state for this; [supported] is
 * still parsed and reported, but the Settings switch does not gate on it.
 */
data class HubNightMode(val supported: Boolean, val enabled: Boolean) {
    companion object {
        /** A hub without the driver, an older hub without the route, or one we couldn't ask. */
        val Unsupported = HubNightMode(supported = false, enabled = false)
    }
}

/** The `GET /api/version` feature a hub lists only when its kernel has the light driver. */
const val HUB_FEATURE_NIGHT_MODE = "night-mode"

/**
 * Whether `GET /api/version` advertises night mode. A hub older than this feature, or one that
 * can't say (null), doesn't: the apps never offer what the hub would refuse.
 */
fun hubSupportsNightMode(versionJson: JsonObject?): Boolean {
    val features = versionJson?.get("features") as? JsonArray ?: return false
    return features.any { (it as? JsonPrimitive)?.takeIf { p -> p.isString }?.content == HUB_FEATURE_NIGHT_MODE }
}

/** Reads `GET` and `POST /api/night-mode`'s `{ supported, enabled }`; anything else is [HubNightMode.Unsupported]. */
fun parseHubNightMode(json: JsonObject?): HubNightMode {
    val supported = (json?.get("supported") as? JsonPrimitive)?.takeIf { !it.isString }?.content == "true"
    if (!supported) return HubNightMode.Unsupported
    val enabled = (json?.get("enabled") as? JsonPrimitive)?.takeIf { !it.isString }?.content == "true"
    return HubNightMode(supported = true, enabled = enabled)
}

/**
 * What "Find my hub" asks the hub for. `find` lights the hub whatever night mode says, and gives
 * the light back after ten seconds; only a hub that advertises night mode has it (older hubs
 * refuse the name), so the others keep the old `pairing_start` blink.
 */
fun findHubLedAction(nightMode: HubNightMode?): String =
    if (nightMode?.supported == true) "find" else "pairing_start"
