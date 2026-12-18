package app.melodious.protocol.rest

import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive

/**
 * USB Bluetooth LE dongle on hci1 (W7, codex_ble). The hub advertises the
 * "ble-devices" feature in `GET /api/version` when codex_ble is bound to
 * the dongle. 3.0 is Linux 6.18 only, so the apps no longer show a
 * kernel-gated state for this; [supported] is still parsed and reported,
 * but the settings UI does not gate the switch on it. Bond key material
 * never appears in any of these models: codex_ble reports identities and
 * flags only.
 */
data class HubBleEnable(val supported: Boolean, val enabled: Boolean, val bound: Boolean) {
    companion object {
        /** A stock-kernel hub, an older hub without the route, or one we couldn't ask. */
        val Unsupported = HubBleEnable(supported = false, enabled = false, bound = false)
    }
}

/** The `GET /api/version` feature a hub lists only when codex_ble is bound on hci1. */
const val HUB_FEATURE_BLE_DEVICES = "ble-devices"

/** Whether `GET /api/version` advertises USB BLE. Older hubs don't say, so they don't get it. */
fun hubSupportsBle(versionJson: JsonObject?): Boolean {
    val features = versionJson?.get("features") as? JsonArray ?: return false
    return features.any { (it as? JsonPrimitive)?.takeIf { p -> p.isString }?.content == HUB_FEATURE_BLE_DEVICES }
}

private fun jsonBool(json: JsonObject?, key: String): Boolean =
    (json?.get(key) as? JsonPrimitive)?.takeIf { !it.isString }?.content == "true"

/** Reads `GET`/`POST /api/ble/enable`'s `{ supported, enabled, bound }`; unsure is unsupported. */
fun parseHubBleEnable(json: JsonObject?): HubBleEnable {
    val supported = jsonBool(json, "supported")
    if (!supported) return HubBleEnable.Unsupported
    return HubBleEnable(supported = true, enabled = jsonBool(json, "enabled"), bound = jsonBool(json, "bound"))
}

/** One device from `GET /api/ble/scan` (codex_ble via codex_webui). */
data class BleScanDevice(
    val address: String,
    val addrType: Int,
    val name: String,
    val rssi: Int?,
)

/** One bonded peer from `GET /api/ble/bonds` (identity only, never keys). */
data class BleBond(val address: String, val addrType: Int, val secureConnections: Boolean)

fun parseBleScanDevices(json: JsonObject?): List<BleScanDevice> {
    val list = json?.get("devices") as? JsonArray ?: return emptyList()
    return list.mapNotNull { item ->
        val obj = item as? JsonObject ?: return@mapNotNull null
        val address = (obj["address"] as? JsonPrimitive)?.takeIf { it.isString }?.content
            ?: return@mapNotNull null
        BleScanDevice(
            address = address,
            addrType = (obj["addrType"] as? JsonPrimitive)?.content?.toIntOrNull() ?: 0,
            name = (obj["name"] as? JsonPrimitive)?.takeIf { it.isString }?.content ?: "",
            rssi = (obj["rssi"] as? JsonPrimitive)?.content?.toIntOrNull(),
        )
    }
}

fun parseBleBonds(json: JsonObject?): List<BleBond> {
    val list = json?.get("bonds") as? JsonArray ?: return emptyList()
    return list.mapNotNull { item ->
        val obj = item as? JsonObject ?: return@mapNotNull null
        val address = (obj["address"] as? JsonPrimitive)?.takeIf { it.isString }?.content
            ?: return@mapNotNull null
        BleBond(
            address = address,
            addrType = (obj["addrType"] as? JsonPrimitive)?.content?.toIntOrNull() ?: 0,
            secureConnections = jsonBool(obj, "secureConnections"),
        )
    }
}

/** The Harmony device id for a BLE address: "ble" + lowercase hex (the Lua writer's pattern). */
fun bleDeviceEntity(address: String): String? {
    val hex = address.filter { it.isDigit() || it in 'a'..'f' || it in 'A'..'F' }.lowercase()
    return if (hex.length == 12) "ble$hex" else null
}
