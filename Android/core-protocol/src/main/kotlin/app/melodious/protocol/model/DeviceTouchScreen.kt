package app.melodious.protocol.model

import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.longOrNull
import kotlinx.serialization.json.put
import kotlinx.serialization.json.putJsonObject

/** Where a device's Touch screen (`16417Device<id>`) comes from; see [DeviceTouchScreens.state]. */
enum class DeviceTouchScreen {
    /** A screen remote is known and the device has no screen yet. */
    NONE,
    /** Made on this hub, so it can be rebuilt or removed. */
    MADE,
    /** Logitech's own, never touched. */
    LOGITECH,
    /** A Home Assistant device: its screen follows the device set. */
    MANAGED,
    /** No Touch map to copy and no screen remote known to be paired. */
    NO_TOUCH,
}

data class DeviceScreenKey(val key: String, val label: String, val command: String?, val overridden: Boolean)

/**
 * Device screens on Harmony remotes with a screen. The hub builds them from a device's commands
 * (`POST /api/device-screen`); same rules as the web UI's touchScreenState in ir-model.js.
 */
object DeviceTouchScreens {
    const val SYNC_NOTE = "A remote with a screen picks up changes on its next sync."

    /** Logitech issued every map ID at or below this (codexactivity.lua). */
    private const val MAP_ID_FLOOR = 52944089L

    private fun JsonObject.text(key: String): String? = (this[key] as? JsonPrimitive)?.contentOrNull
    private fun JsonObject.present(key: String): Boolean = this[key] != null && this[key] !is JsonNull
    private fun maps(snapshot: HubConfigSnapshot): List<JsonObject> =
        (snapshot.mapList["ButtonMaps"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }

    private fun screen(maps: List<JsonObject>, deviceId: String): JsonObject? =
        maps.firstOrNull { it.text("ButtonMapIdentifier") == "16417Device$deviceId" }

    fun state(snapshot: HubConfigSnapshot, deviceId: String, pairedRemoteEquadIds: List<String> = emptyList()): DeviceTouchScreen {
        val maps = maps(snapshot)
        val screen = screen(maps, deviceId)
        if (screen != null && ((screen["ButtonMapId-"] as? JsonPrimitive)?.longOrNull ?: 0L) <= MAP_ID_FLOOR) {
            return DeviceTouchScreen.LOGITECH
        }
        val device = DeviceSettingsModel.deviceEntry(snapshot, deviceId)?.get("Device") as? JsonObject
        val detected = (device?.get("AutoDetectedDevice") as? JsonObject)?.text("Id")
        // The hub's IP devices (Home Assistant, network TVs, Switch 2 wake and
        // Bluetooth keyboard targets): their writer builds the screen with the device.
        if (detected?.startsWith("melodious-ha-") == true ||
            detected?.startsWith("melodious-androidtv-") == true ||
            detected?.startsWith("melodious-webos-") == true ||
            detected?.startsWith("melodious-switch2-") == true ||
            detected?.startsWith("melodious-bt-") == true) return DeviceTouchScreen.MANAGED
        if (screen != null) return DeviceTouchScreen.MADE
        val hasTouch = maps.any {
            it.text("ButtonMapIdentifier")?.startsWith("16417") == true && it.present("SurfaceId-") && it.present("RemoteId-")
        }
        // An offline hub can build from nothing when a screen remote (any 16417 skin) is paired.
        return if (hasTouch || "16417" in pairedRemoteEquadIds) DeviceTouchScreen.NONE else DeviceTouchScreen.NO_TOUCH
    }

    fun keyRows(snapshot: HubConfigSnapshot, deviceId: String): List<DeviceScreenKey> {
        val screen = screen(maps(snapshot), deviceId)
        val overrides = screen?.get("MelodiousDeviceKeyOverrides") as? JsonObject
        val commands = (screen?.get("Buttons") as? JsonArray).orEmpty().mapNotNull { value ->
            val button = value as? JsonObject ?: return@mapNotNull null
            if (button.text("__type")?.contains("HardRemoteButton") != true) return@mapNotNull null
            val action = button["ButtonAction"] as? JsonObject ?: return@mapNotNull null
            if (action.text("DeviceId-") != deviceId) return@mapNotNull null
            val key = button.text("ButtonKey") ?: return@mapNotNull null
            key to action.text("CommandName")
        }.toMap()
        // Digits are soft buttons on the 16417. Home is specific to the device screen.
        return (RemoteLayout.BUTTON_KEY_BY_LABEL + ("Home" to "Home")).mapNotNull { (label, buttonKey) ->
            if (buttonKey.startsWith("Number")) return@mapNotNull null
            val key = if (buttonKey == "Dvr") "DVR" else buttonKey
            DeviceScreenKey(key, label, commands[key], overrides?.containsKey(key) == true)
        }
    }

    /** Body for `POST /api/device-screen`. */
    fun requestBody(deviceId: String, remove: Boolean): JsonObject = JsonObject(
        mapOf("deviceId" to JsonPrimitive(deviceId), "remove" to JsonPrimitive(remove))
    )

    /** Only changed keys are sent; a null command is an explicit Clear. */
    fun keyRequestBody(deviceId: String, changes: Map<String, String?>, reset: Boolean): JsonObject = buildJsonObject {
        put("deviceId", deviceId)
        if (reset) put("resetKeys", true)
        else putJsonObject("hardKeys") {
            for ((key, command) in changes) putJsonObject(key) {
                if (command == null) put("clear", true) else put("command", command)
            }
        }
    }
}
