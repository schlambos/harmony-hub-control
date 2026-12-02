package app.melodious.protocol.catalog

import kotlinx.coroutines.CancellationException
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put

const val TEMP_DEVICE_PREFIX = "Melodious temp"
const val PROTOCOL_LIST_TRIES = 3
const val PROTOCOL_LIST_RETRY_MS = 2000L

// DeviceCapability -> TransportType bits (stock enums: BluetoothHid 17 -> 32,
// BluetoothAvrcp 20 -> 8, Infrared 30 -> 1).
private val CAPABILITY_TRANSPORT = mapOf(17L to 32L, 20L to 8L, 30L to 1L)

internal fun protocolName(protocol: JsonObject): String =
    (protocol["Name"] as? JsonPrimitive)?.content.orEmpty()

private fun JsonObject.longField(name: String): Long? =
    (this[name] as? JsonPrimitive)?.takeIf { !it.isString && it !is JsonNull }?.let { parseIntegerElement(it) }

private fun JsonObject.textField(name: String): String? =
    (this[name] as? JsonPrimitive)?.takeIf { it.isString }?.content?.takeIf { it.isNotEmpty() }

internal fun accountDeviceId(device: JsonObject): Long? = device.longField("Id-")

/** Protocol name -> ProtocolId as the commands name them. */
fun protocolIdsByName(commands: JsonElement?): Map<String, Long> {
    val result = LinkedHashMap<String, Long>()
    for (el in commands as? JsonArray ?: return result) {
        val cmd = el as? JsonObject ?: continue
        val keycode = cmd.textField("KeyCode") ?: continue
        if (!keycode.startsWith("G:")) continue
        val name = keycode.substring(2).substringBefore(":")
        val pid = cmd.longField("ProtocolId")
        if (name.isNotEmpty() && pid != null && pid > 0) result.putIfAbsent(name, pid)
    }
    return result
}

/**
 * The Device object stock `getBackendDeviceModel` builds for a catalog match (no
 * auto-detected IP device, a hub remote), named so it is recognisable if it ever had to
 * be removed by hand. Mirrors harmony_catalog.py temp_device.
 */
fun tempDevice(match: JsonObject, globalDevice: JsonObject): JsonObject {
    val manufacturer = globalDevice.textField("Manufacturer") ?: match.textField("Manufacturer")
        ?: globalDevice.textField("PrimaryManufacturerAlias") ?: ""
    val model = globalDevice.textField("Model") ?: match.textField("DeviceModel")
        ?: globalDevice.textField("PrimaryModelAlias") ?: ""
    val capabilities = globalDevice["DeviceCapabilitiesWithPriority"] as? JsonArray
        ?: match["PrioritizedDeviceCapabilityList"] as? JsonArray
        ?: JsonArray(emptyList())
    var transport = 0L
    for (item in capabilities) {
        val capability = (item as? JsonObject)?.longField("DeviceCapability") ?: continue
        transport = transport or (CAPABILITY_TRANSPORT[capability] ?: 0L)
    }
    if (transport == 0L) transport = 1L
    val globalId = match["Id-"] ?: globalDevice["Id"] ?: JsonNull
    val isMultiCode = ((match["IsMultiCode"] ?: globalDevice["IsMultiCode"]) as? JsonPrimitive)?.booleanOrNull ?: false
    return buildJsonObject {
        put("IsScartCableSupported", false)
        put("GlobalLanguageVersionId-", match["GlobalLanguageVersionId-"] ?: globalDevice["DefaultGlobalLanguageVersionId"] ?: JsonNull)
        put("GlobalDeviceSearchType", match["GlobalDeviceSearchType"] ?: JsonPrimitive(2))
        put("ParentDevice-", globalId)
        put("ActivityIds", JsonNull)
        put("AutoDetectedDevice", JsonNull)
        put("BTAddress", JsonNull)
        put("Characterization", -1)
        put("ControlPort", if (transport and 1L != 0L) JsonPrimitive(1) else JsonNull)
        put("DeviceCapabilitiesWithPriority", capabilities)
        put("DeviceClassification", 0)
        put("DeviceOrder", 0)
        put("DeviceSearchType", 2)
        put("DeviceType", match["DeviceType"] ?: globalDevice["DeviceType"] ?: JsonNull)
        put("DongleIndex", 0)
        put("DongleRFID", 0)
        put("EncodedEdid", JsonNull)
        put("GlobalDeviceVersionId-", globalId)
        put("IsKeyboardAssociated", false)
        put("IsMultiCode", isMultiCode)
        put("Manufacturer", manufacturer)
        put("Model", model)
        put("Name", "$TEMP_DEVICE_PREFIX $manufacturer $model".trim())
        put("ParentDeviceManufacturer", manufacturer)
        put("ParentDeviceModel", model)
        put("PictureId", JsonNull)
        put("PrivateAddType", 0)
        put("RegionalCharset", JsonNull)
        put("SetupState", 1)
        put("State", 1)
        put("SuggestedDisplay", "DEFAULT")
        put("Transport", transport)
    }
}

/**
 * Get protocols the account lacks the way stock Harmony did: add the device to the
 * account, read the account's ProtocolList, then remove the device. Only devices that
 * were not on the account before are ever removed. Mirrors harmony_catalog.py
 * fetch_protocols_by_adding_device.
 */
internal suspend fun fetchProtocolsByAddingDevice(
    catalog: CatalogAccountApi,
    commands: JsonElement?,
    match: JsonObject,
    globalDevice: JsonObject,
    missing: Set<String>,
    sleep: suspend (Long) -> Unit,
): Pair<List<JsonObject>, JsonObject> {
    val device = tempDevice(match, globalDevice)
    val deviceName = (device["Name"] as JsonPrimitive).content
    val operations = listOf(DEVICE_LIST_OPERATION, SAVE_DEVICE_OPERATION, PROTOCOL_LIST_OPERATION, DELETE_DEVICES_OPERATION)
    var status = "failed"
    var detail = ""
    var added = emptyList<Long>()
    var removed = false
    var removeError: String? = null
    fun note() = buildJsonObject {
        put("status", status)
        put("device_name", deviceName)
        put("added_ids", buildJsonArray { added.forEach { add(JsonPrimitive(it)) } })
        put("removed", removed)
        put("detail", detail)
        put("operations", buildJsonArray { operations.forEach { add(JsonPrimitive(it)) } })
        removeError?.let { put("remove_error", it) }
    }
    val offered = catalog.operations()
    val absent = operations.filter { it !in offered }
    if (absent.isNotEmpty()) {
        status = "not-offered"
        detail = "Logitech's service list has no ${absent.joinToString(", ")} for this sign-in"
        return emptyList<JsonObject>() to note()
    }
    val before = try {
        catalog.accountDevices().map { accountDeviceId(it) }.toSet()
    } catch (e: CancellationException) {
        throw e
    } catch (e: CatalogError) {
        if (e.accessDenied) throw e
        detail = "could not read the account's devices before adding: ${e.message}"
        return emptyList<JsonObject>() to note()
    }
    val globalId = device["ParentDevice-"]
    var protocols = emptyList<JsonObject>()
    try {
        val saveError = try {
            catalog.saveDevice(device)
            null
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            e
        }
        added = catalog.accountDevices().filter { d ->
            val id = accountDeviceId(d)
            id != null && id !in before &&
                (d["ParentDevice-"] == globalId || d["GlobalDeviceVersionId-"] == globalId || d.textField("Name") == deviceName)
        }.mapNotNull { accountDeviceId(it) }.sorted()
        if (saveError != null && added.isEmpty()) {
            detail = "Logitech didn't add the device to the account: ${saveError.message}"
            return emptyList<JsonObject>() to note()
        }
        var reads = 0
        while (true) {
            reads += 1
            protocols = selectNeededProtocols(catalog.protocolList(), commands).filter { protocolName(it) in missing }
            if (protocols.size >= missing.size || reads >= PROTOCOL_LIST_TRIES) break
            sleep(PROTOCOL_LIST_RETRY_MS)
        }
        status = "ok"
        detail = "$reads ProtocolList read(s) with the device on the account"
    } catch (e: CancellationException) {
        throw e
    } catch (e: Exception) {
        detail = e.message ?: e.javaClass.simpleName
    } finally {
        if (added.isNotEmpty()) {
            try {
                catalog.deleteDevices(added)
                val left = catalog.accountDevices().mapNotNull { accountDeviceId(it) }.filter { it in added }
                removed = left.isEmpty()
                if (left.isNotEmpty()) removeError = "the device was still on the account after removal"
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                removeError = e.message ?: e.javaClass.simpleName
            }
        }
    }
    return protocols to note()
}
