package app.melodious.protocol.catalog

import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.long
import kotlinx.serialization.json.put
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

// Protocols the account lacks arrive by briefly adding the device to the Logitech
// account, as stock Harmony did (#285). Mirrors tools/catalog/test_protocol_fetch.py.
private val FIXTURE = Json.parseToJsonElement(
    File("../../tools/catalog/fixtures/arcam-avr390-rc5.json").readText()
).jsonObject
private val RC5 = FIXTURE["protocol"]!!.jsonObject
private val MATCH = FIXTURE["match"]!!.jsonObject
private val GLOBAL_DEVICE = FIXTURE["global_device"]!!.jsonObject
private val ARCAM_COMMANDS = JsonArray(FIXTURE["commands"]!!.jsonArray.map { cmd ->
    JsonObject(cmd.jsonObject.filterKeys { it != "_rc5" })
})
private val SAMSUNG_686 = Json.parseToJsonElement(
    """{"__type":"IrProtocol","Id-":686,"Name":"Samsung 16 and 20 Bit","CarrierFrequency":38000,
      "IRSegments":[{"Header":[],"Payload":{"NumberOfBits":16,"Encodings":[]},"Trailer":[],"TotalLength":0,"Name":"Samsung 16 and 20 Bit"}],
      "CodeSegments":[],"KeyCode":{"Start":null,"Repeat":[{"SegmentType":1,"SegmentName":"Samsung 16 and 20 Bit"}],"Finish":null}}"""
).jsonObject
private val ALL_OPS = listOf(
    PROTOCOL_LIST_OPERATION, DEVICE_LIST_OPERATION, SAVE_DEVICE_OPERATION, DELETE_DEVICES_OPERATION, HOUSEHOLD_OPERATION,
)
private const val ACCOUNT = "acct-42"
private val HUB_REMOTE = Json.parseToJsonElement("""{"Id-":15390924,"SkinId":106,"IsActiveRemote":true}""")

/** Logitech as the live probe showed it: the account's ProtocolList holds the protocols of the account's devices. */
private class FakeLogitech(
    devices: List<JsonObject> = emptyList(),
    val protocolsByGlobal: Map<Long, List<JsonObject>> = mapOf(337037L to listOf(RC5), 523365L to listOf(SAMSUNG_686)),
    val saveFails: Boolean = false,
    val deleteFails: Boolean = false,
    val lagReads: Int = 0,
    val ops: List<String> = ALL_OPS,
    val remotes: List<JsonElement> = listOf(HUB_REMOTE),
) : CatalogAccountApi {
    override val accountId = ACCOUNT
    var householdReads = 0

    override suspend fun household(): JsonElement {
        householdReads += 1
        return Json.parseToJsonElement(
            """{"Accounts":[{"Id-":"$ACCOUNT","IsRemoved":false,"ProductIdentifier":"97","Remotes":${JsonArray(remotes)}}]}"""
        )
    }

    val devices = LinkedHashMap<Long, JsonObject>().apply { devices.forEach { put(it["Id-"]!!.jsonPrimitive.long, it) } }
    val newIds = HashSet<Long>()
    val saved = mutableListOf<JsonObject>()
    val deleted = mutableListOf<List<Long>>()
    private var nextId = 90000001L
    private var readsSinceSave = 0

    override suspend fun operations() = ops.associateWith { CatalogOperation(it, "", "") }

    override suspend fun protocolList(): List<JsonObject> {
        readsSinceSave += 1
        val lagging = readsSinceSave <= lagReads
        return devices.entries.filter { !(lagging && it.key in newIds) }
            .flatMap { protocolsByGlobal[it.value["ParentDevice-"]?.jsonPrimitive?.long] ?: emptyList() }
            .distinct()
    }

    override suspend fun accountDevices() = devices.values.toList()

    override suspend fun saveDevice(device: JsonObject): JsonElement? {
        if (saveFails) throw CatalogError("$SAVE_DEVICE_OPERATION failed with HTTP 400: Device limit reached")
        saved.add(device)
        val id = nextId++
        devices[id] = JsonObject(device + ("Id-" to JsonPrimitive(id)))
        newIds.add(id)
        readsSinceSave = 0
        return null
    }

    override suspend fun deleteDevices(ids: List<Long>): JsonElement {
        if (deleteFails) throw CatalogError("$DELETE_DEVICES_OPERATION failed with HTTP 500")
        deleted.add(ids)
        ids.forEach { devices.remove(it) }
        return JsonPrimitive(true)
    }
}

private fun device(id: Long, parent: Long, name: String = "Device $id") = buildJsonObject {
    put("Id-", id)
    put("Name", name)
    put("ParentDevice-", parent)
}

class CatalogAccountAddTest {
    private fun fetch(
        fake: FakeLogitech,
        commands: JsonArray = ARCAM_COMMANDS,
        sleeps: MutableList<Long> = mutableListOf(),
        allow: Boolean = true,
        asked: MutableList<Pair<String, List<String>>> = mutableListOf(),
        log: MutableList<String> = mutableListOf(),
    ) = runBlocking {
        fetchNeededProtocols(
            fake, commands, match = MATCH, globalDevice = GLOBAL_DEVICE, sleep = { sleeps.add(it) },
            confirm = { name, protocols -> asked.add(name to protocols); allow }, log = { log.add(it) },
        )
    }

    private fun ids(protocols: List<JsonObject>) = protocols.map { it["Id-"]!!.jsonPrimitive.long }

    @Test
    fun `Arcam RC5 arrives by adding the device and the account is left as it was`() {
        val fake = FakeLogitech(devices = listOf(device(111, 523365, "Living Room TV")))
        val sleeps = mutableListOf<Long>()
        val asked = mutableListOf<Pair<String, List<String>>>()
        val log = mutableListOf<String>()
        val (protocols, note) = fetch(fake, sleeps = sleeps, asked = asked, log = log)
        assertEquals(listOf("Melodious temp Arcam AVR390" to listOf("Philips RC5 13 Bit Toggle")), asked)
        assertEquals(
            listOf(
                "Logitech account devices before: 111 \"Living Room TV\"",
                "ADDED 90000001 \"Melodious temp Arcam AVR390\"",
                "FETCHED 674 Philips RC5 13 Bit Toggle",
                "REMOVED 90000001",
                "Logitech account devices after: 111 \"Living Room TV\" (same as before)",
            ),
            log,
        )
        assertEquals(listOf(674L), ids(protocols))
        assertEquals(JsonArray(emptyList()), note["missing"])
        assertEquals(JsonPrimitive(674), note["ids"]!!.jsonObject["Philips RC5 13 Bit Toggle"])
        assertTrue(note["sources"]!!.jsonObject["Philips RC5 13 Bit Toggle"]!!.jsonPrimitive.content
            .startsWith("$SAVE_DEVICE_OPERATION then $PROTOCOL_LIST_OPERATION"))
        val add = note["account_add"]!!.jsonObject
        assertEquals("ok", add["status"]!!.jsonPrimitive.content)
        assertEquals(true, add["removed"]!!.jsonPrimitive.content.toBoolean())
        assertEquals("Melodious temp Arcam AVR390", add["device_name"]!!.jsonPrimitive.content)
        assertEquals(listOf(111L), fake.devices.keys.toList())
        assertEquals(listOf(listOf(90000001L)), fake.deleted)
        assertEquals(emptyList<Long>(), sleeps)
        val sent = fake.saved.single()
        assertEquals(337037L, sent["ParentDevice-"]!!.jsonPrimitive.long)
        assertEquals(1L, sent["Transport"]!!.jsonPrimitive.long)
        assertEquals(1L, sent["ControlPort"]!!.jsonPrimitive.long)
    }

    @Test
    fun `a protocol already on the account needs no account write`() {
        val fake = FakeLogitech(devices = listOf(device(5, 337037)))
        val (protocols, note) = fetch(fake)
        assertEquals(listOf(674L), ids(protocols))
        assertNull(note["account_add"])
        assertTrue(fake.saved.isEmpty())
        assertTrue(fake.deleted.isEmpty())
    }

    @Test
    fun `a slow ProtocolList is read again and nothing listed is reported`() {
        val slow = FakeLogitech(lagReads = 1)
        val sleeps = mutableListOf<Long>()
        assertEquals(listOf(674L), ids(fetch(slow, sleeps = sleeps).first))
        assertEquals(listOf(PROTOCOL_LIST_RETRY_MS), sleeps)
        assertTrue(slow.devices.isEmpty())

        val none = FakeLogitech(protocolsByGlobal = emptyMap())
        val (protocols, note) = fetch(none)
        assertTrue(protocols.isEmpty())
        assertEquals(JsonArray(listOf(JsonPrimitive("Philips RC5 13 Bit Toggle"))), note["missing"])
        assertTrue(none.devices.isEmpty())
    }

    @Test
    fun `a refused add deletes nothing and a failed removal is recorded`() {
        val refused = FakeLogitech(saveFails = true)
        val add = fetch(refused).second["account_add"]!!.jsonObject
        assertEquals("failed", add["status"]!!.jsonPrimitive.content)
        assertTrue(add["detail"]!!.jsonPrimitive.content.contains("Device limit reached"))
        assertTrue(refused.deleted.isEmpty())

        val stuck = FakeLogitech(deleteFails = true)
        val (protocols, note) = fetch(stuck)
        assertEquals(listOf(674L), ids(protocols))
        val stuckAdd = note["account_add"]!!.jsonObject
        assertFalse(stuckAdd["removed"]!!.jsonPrimitive.content.toBoolean())
        assertTrue(stuckAdd["remove_error"]!!.jsonPrimitive.content.contains("HTTP 500"))
    }

    @Test
    fun `devices already on the account are never removed and missing operations write nothing`() {
        val twin = FakeLogitech(devices = listOf(device(7, 999, "Melodious temp Arcam AVR390")))
        fetch(twin)
        assertEquals(listOf(7L), twin.devices.keys.toList())
        assertEquals(listOf(listOf(90000001L)), twin.deleted)

        val noDelete = FakeLogitech(ops = ALL_OPS - DELETE_DEVICES_OPERATION)
        val add = fetch(noDelete).second["account_add"]!!.jsonObject
        assertEquals("not-offered", add["status"]!!.jsonPrimitive.content)
        assertTrue(noDelete.saved.isEmpty())
    }

    @Test
    fun `a protocol built into the hub needs no question and no write`() {
        val commands = Json.parseToJsonElement(
            """[{"Name":"PowerToggle","KeyCode":"G:Samsung 16 and 20 Bit:()(0x0CF0_1x00EF1)():3","ProtocolId":686}]"""
        ).jsonArray
        val fake = FakeLogitech()
        val asked = mutableListOf<Pair<String, List<String>>>()
        val (protocols, note) = fetch(fake, commands = commands, asked = asked)
        assertTrue(protocols.isEmpty())
        assertTrue(asked.isEmpty())
        assertTrue(fake.saved.isEmpty())
        assertEquals(JsonArray(emptyList()), note["missing"])
        assertEquals(
            "built into the Melodious hub, nothing to fetch",
            note["sources"]!!.jsonObject["Samsung 16 and 20 Bit"]!!.jsonPrimitive.content,
        )
    }

    @Test
    fun `without consent nothing is written`() {
        val fake = FakeLogitech()
        val asked = mutableListOf<Pair<String, List<String>>>()
        val (protocols, note) = fetch(fake, allow = false, asked = asked)
        assertEquals(1, asked.size)
        assertTrue(protocols.isEmpty())
        assertTrue(fake.saved.isEmpty())
        assertTrue(fake.deleted.isEmpty())
        assertEquals("declined", note["account_add"]!!.jsonObject["status"]!!.jsonPrimitive.content)
        assertEquals(JsonArray(listOf(JsonPrimitive("Philips RC5 13 Bit Toggle"))), note["missing"])
    }

    @Test
    fun `an account with no hub or remote is never asked or written to`() {
        val inactive = Json.parseToJsonElement("""{"Id-":1,"IsActiveRemote":false}""")
        for (remotes in listOf(emptyList(), listOf(inactive))) {
            val fake = FakeLogitech(remotes = remotes)
            val asked = mutableListOf<Pair<String, List<String>>>()
            val add = fetch(fake, asked = asked).second["account_add"]!!.jsonObject
            assertEquals("no-hub", add["status"]!!.jsonPrimitive.content)
            assertTrue(add["detail"]!!.jsonPrimitive.content.contains("no Harmony hub or remote registered"))
            assertTrue(asked.isEmpty())
            assertTrue(fake.saved.isEmpty())
            assertTrue(fake.devices.isEmpty())
        }
    }
}
