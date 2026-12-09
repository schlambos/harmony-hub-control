package app.melodious.protocol.model

import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.jsonPrimitive

/**
 * A home-control device the Logitech app added (#352). These live in the hub's
 * `AutomationConfig.json`, not in `DeviceList`, so they are their own group on
 * the Devices page. [alsoClears] names every reference a removal clears, in the
 * hub's fixed order, so the confirm sheet can say what else goes.
 * Melodious's own Home Assistant devices are ordinary `DeviceList` devices and
 * are never here: the integration manages those.
 */
data class HomeControlDevice(
    val id: String,
    val name: String,
    val type: String,
    val manufacturer: String,
    val model: String,
    val gatewayId: String,
    val gatewayName: String,
    /** True when this is the last device on its bridge or account, so the removal takes that too. */
    val gatewayLastDevice: Boolean,
    val alsoClears: List<String>,
) {
    /** What it is and which bridge or account it is on. */
    val subtitle: String
        get() {
            val what = KINDS[type] ?: type.ifBlank { "Device" }
            val parts = mutableListOf(what)
            val made = listOf(manufacturer, model).filter { it.isNotBlank() }
            if (made.isNotEmpty()) parts += made.joinToString(" ")
            if (gatewayName.isNotBlank()) parts += "on $gatewayName"
            return parts.joinToString(" · ")
        }

    /** The confirm sheet's text: what goes, and what else goes with it. */
    val confirmText: String
        get() {
            val lead = "Remove $name from this hub? This cannot be undone."
            return if (alsoClears.isEmpty()) "$lead Nothing else refers to it."
            else "$lead Also clears: ${alsoClears.joinToString(", ")}."
        }

    companion object {
        const val GROUP_LABEL = "Home control (added in the Logitech app)"

        private val KINDS = mapOf(
            "lamp" to "Light",
            "extScene" to "Scene",
            "plug" to "Plug",
            "thermostat" to "Thermostat",
            "lock" to "Lock",
            "covering" to "Blind",
            "keypad" to "Keypad",
        )

        /** One group note for the whole list: what a removal does, and what a bridge that still
         *  reports a device does about it. */
        fun groupNote(devices: List<HomeControlDevice>): String {
            if (devices.isEmpty()) return ""
            val base = "These were added in the Logitech app. Removing one clears every reference to it, " +
                "including its home-control buttons and any activity step that sets it."
            return if (devices.any { it.gatewayLastDevice }) base
            else "$base A bridge that still reports a device adds it back the next time the hub restarts that bridge's plugin."
        }

        /** The devices the hub reported, in the hub's order. Anything without an id is dropped
         *  rather than rendered, so a hub answering an older shape shows nothing. */
        fun fromAnswer(answer: JsonObject?): List<HomeControlDevice> {
            val list = answer?.get("devices") as? JsonArray ?: return emptyList()
            return list.mapNotNull { (it as? JsonObject)?.toDevice() }
        }

        private fun JsonObject.toDevice(): HomeControlDevice? {
            val id = string("id") ?: return null
            if (id.isBlank()) return null
            return HomeControlDevice(
                id = id,
                name = string("name") ?: id,
                type = string("type").orEmpty(),
                manufacturer = string("manufacturer").orEmpty(),
                model = string("model").orEmpty(),
                gatewayId = string("gatewayId").orEmpty(),
                gatewayName = string("gatewayName").orEmpty(),
                gatewayLastDevice = (get("gatewayLastDevice") as? JsonPrimitive)?.booleanOrNull == true,
                alsoClears = (get("alsoClears") as? JsonArray)
                    ?.mapNotNull { (it as? JsonPrimitive)?.takeIf { p -> p.isString }?.contentOrNull }
                    ?.filter { it.isNotBlank() }
                    .orEmpty(),
            )
        }

        private fun JsonObject.string(key: String): String? =
            (get(key) as? JsonPrimitive)?.contentOrNull
    }
}
