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

/** Protocols a Melodious hub adds by itself (BUILTIN_PROTOCOLS in codex_webui.c): never worth an account write. */
val BUILTIN_HUB_PROTOCOL_NAMES: Set<String> = setOf(
    "Toshiba 32 Bit", "Sony 15 Bit", "Sony 20 Bit", "Cambridge 32 Bit Dual", "Saitek 11 Bit", "MemorexO1 32 Bit", "Samsung 16 and 20 Bit",
)

/** Asked before anything is written to the Logitech account: (device name, protocol names) -> allowed. */
typealias AccountWriteConsent = suspend (deviceName: String, protocols: List<String>) -> Boolean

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

/**
 * Whether the signed-in account has a Harmony hub or remote registered, from a
 * GetMyHousehold answer (Accounts[].Remotes[]); null when it doesn't say.
 */
fun accountHasHub(household: JsonElement?, accountId: String): Boolean? {
    var body = household as? JsonObject
    if (body != null && body["Accounts"] !is JsonArray) body = (body["Household"] ?: body["Data"]) as? JsonObject
    val accounts = body?.get("Accounts") as? JsonArray ?: return null
    for (el in accounts) {
        val account = el as? JsonObject ?: continue
        val id = ((account["Id-"] ?: account["Id"]) as? JsonPrimitive)?.content
        if (id != accountId) continue
        if ((account["IsRemoved"] as? JsonPrimitive)?.booleanOrNull == true) return false
        val remotes = account["Remotes"] as? JsonArray ?: return false
        return remotes.any { r ->
            r is JsonObject && (r["IsActiveRemote"] as? JsonPrimitive)?.booleanOrNull != false
        }
    }
    return false
}

private fun describeDevices(devices: List<JsonObject>): String =
    devices.joinToString(", ") { "${accountDeviceId(it)} \"${it.textField("Name").orEmpty()}\"" }.ifEmpty { "none" }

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
 * account, read the account's ProtocolList, then remove the device. Nothing is written
 * unless the account has a hub or remote registered and [confirm] says yes. Only
 * devices that were not on the account before are ever removed. Mirrors
 * harmony_catalog.py fetch_protocols_by_adding_device.
 */
internal suspend fun fetchProtocolsByAddingDevice(
    catalog: CatalogAccountApi,
    commands: JsonElement?,
    match: JsonObject,
    globalDevice: JsonObject,
    missing: Set<String>,
    sleep: suspend (Long) -> Unit,
    confirm: AccountWriteConsent? = null,
    log: (String) -> Unit = {},
): Pair<List<JsonObject>, JsonObject> {
    val device = tempDevice(match, globalDevice)
    val deviceName = (device["Name"] as JsonPrimitive).content
    val operations = listOf(
        HOUSEHOLD_OPERATION, DEVICE_LIST_OPERATION, SAVE_DEVICE_OPERATION, PROTOCOL_LIST_OPERATION, DELETE_DEVICES_OPERATION,
    )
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
    val hasHub = try {
        accountHasHub(catalog.household(), catalog.accountId)
    } catch (e: CancellationException) {
        throw e
    } catch (e: CatalogError) {
        if (e.accessDenied) throw e
        detail = "could not check the Logitech account for a Harmony hub: ${e.message}"
        return emptyList<JsonObject>() to note()
    }
    if (hasHub != true) {
        status = "no-hub"
        detail = "this Logitech account has no Harmony hub or remote registered, and Logitech only adds devices to an account that has one"
        return emptyList<JsonObject>() to note()
    }
    if (confirm == null || !confirm(deviceName, missing.sorted())) {
        status = "declined"
        detail = "adding the device to your Logitech account wasn't allowed"
        return emptyList<JsonObject>() to note()
    }
    val before = try {
        catalog.accountDevices().also { log("Logitech account devices before: ${describeDevices(it)}") }
            .map { accountDeviceId(it) }.toSet()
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
        added.forEach { log("ADDED $it \"$deviceName\"") }
        var reads = 0
        while (true) {
            reads += 1
            protocols = selectNeededProtocols(catalog.protocolList(), commands).filter { protocolName(it) in missing }
            if (protocols.size >= missing.size || reads >= PROTOCOL_LIST_TRIES) break
            sleep(PROTOCOL_LIST_RETRY_MS)
        }
        protocols.forEach { log("FETCHED ${it["Id-"]} ${protocolName(it)}") }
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
                val afterDevices = catalog.accountDevices()
                val ids = afterDevices.mapNotNull { accountDeviceId(it) }
                val left = ids.filter { it in added }
                removed = left.isEmpty()
                if (left.isNotEmpty()) removeError = "the device was still on the account after removal"
                else log("REMOVED ${added.joinToString(", ")}")
                val same = ids.toSet() == before
                log("Logitech account devices after: ${describeDevices(afterDevices)} (${if (same) "same as before" else "NOT the same as before"})")
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                removeError = e.message ?: e.javaClass.simpleName
            }
        }
    }
    return protocols to note()
}
