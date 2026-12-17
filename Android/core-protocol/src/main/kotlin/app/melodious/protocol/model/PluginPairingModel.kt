package app.melodious.protocol.model

import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive

/** Display-ready state from the generic plugin pair.start/status reply. */
data class PluginPairingView(
    val state: String,
    val message: String,
    val sessionId: String,
    val deviceId: String,
    val values: JsonObject,
    val done: Boolean,
    val ok: Boolean,
)

object PluginPairingModel {
    const val RADIO_NOTICE = "Uses the hub's Bluetooth radio"

    fun usesRadio(manifest: JsonObject): Boolean =
        (manifest["capabilities"] as? JsonArray)?.any { (it as? JsonPrimitive)?.content == "radio" } == true

    fun instruction(type: JsonObject): String {
        val pairing = type["pairing"] as? JsonObject
        return (pairing?.get("instruction") as? JsonPrimitive)?.content
            ?: "Put the device in pairing mode, then choose Find device."
    }

    fun actionLabel(type: JsonObject): String {
        val pairing = type["pairing"] as? JsonObject
        return (pairing?.get("actionLabel") as? JsonPrimitive)?.content ?: "Find device"
    }

    fun view(reply: JsonObject): PluginPairingView {
        val result = (reply["result"] as? JsonObject) ?: reply
        val raw = (result["state"] as? JsonPrimitive)?.content ?: "idle"
        val state = when (raw) {
            "paired" -> "success"
            "failed" -> "error"
            else -> raw
        }
        val error = (result["error"] as? JsonPrimitive)?.content
            ?: (result["error"] as? JsonObject)?.get("message")?.let { (it as? JsonPrimitive)?.content }
            ?: ""
        val message = when (state) {
            "searching" -> "Searching for the console…"
            "connecting", "pairing" -> "Console found. Pairing…"
            "saving" -> "Saving the pairing on the hub…"
            "success" -> "Paired. Review the settings, then add the device."
            "error" -> error.ifEmpty { "Pairing failed. Try again." }
            else -> ""
        }
        val settings = result["settings"] as? JsonObject
        val values = (settings?.get("values") as? JsonObject)
            ?: (result["values"] as? JsonObject)
            ?: JsonObject(emptyMap())
        return PluginPairingView(
            state = state,
            message = message,
            sessionId = (result["sessionId"] as? JsonPrimitive)?.content ?: "",
            deviceId = (result["deviceId"] as? JsonPrimitive)?.content ?: "",
            values = values,
            done = state == "success" || state == "error",
            ok = state == "success",
        )
    }
}
