package app.melodious.protocol.catalog

import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

// Issue #289: the 17 KeyCodes from @timothyallan's Samsung HW-Q990D export (#243).
private val ISSUE_289_CODES = listOf(
    "BluetoothPairing" to "0B946", "DirectionDown" to "0AD52", "DirectionLeft" to "00DF2",
    "DirectionRight" to "08D72", "DirectionUp" to "02DD2", "Info" to "043BC", "Mute" to "08E71",
    "Pause" to "051AE", "Play" to "051AE", "PowerToggle" to "00EF1", "Select" to "051AE",
    "SoundControl" to "0659A", "SoundMode" to "0DE21", "Source" to "0AE51", "VolumeDown" to "01EE1",
    "VolumeUp" to "0EE11", "WakeUp" to "009F6",
)

private val SAMSUNG_PKG = Json.parseToJsonElement(
    """{"schema_version":"0.2.0","resources":{"global_language_commands":[""" +
        ISSUE_289_CODES.joinToString(",") { (name, code) ->
            """{"Name":"$name","KeyCode":"G:Samsung 16 and 20 Bit:()(0x0CF0_1x$code)():3","ProtocolId":686,"Raw":null}"""
        } + "]}}"
)

private fun arcam(note: String?) = Json.parseToJsonElement(
    """{"schema_version":"0.2.0","resources":{"global_language_commands":[
      {"Name":"Power","KeyCode":"G:Philips RC5 13 Bit Toggle:(0x10C)()():3","ProtocolId":41}],
      "protocols":[]${if (note != null) ""","protocol_fetch":$note""" else ""}}}"""
)

class CatalogHubSupportTest {

    private fun version(json: String) = Json.parseToJsonElement(json).jsonObject

    @Test
    fun `hubCatalogSupport reads the hub's own list, else assumes by version`() {
        assertEquals(HubCatalogSupport(LEGACY_BUILTIN_HUB_PROTOCOLS, false), hubCatalogSupport(null))
        assertEquals(listOf("Toshiba 32 Bit", "MemorexO1 32 Bit"), hubCatalogSupport(version("""{"version":"2.1.0"}""")).builtin)
        assertFalse(hubCatalogSupport(version("""{"version":"2.1.0"}""")).bundled)
        assertEquals(HubCatalogSupport(BUILTIN_HUB_PROTOCOLS, true), hubCatalogSupport(version("""{"version":"2.5.0"}""")))
        assertEquals(HubCatalogSupport(BUILTIN_HUB_PROTOCOLS, true), hubCatalogSupport(version("""{"version":"10.0.1"}""")))
        assertEquals(
            HubCatalogSupport(listOf("Toshiba 32 Bit", "New 12 Bit"), true),
            hubCatalogSupport(version("""{"version":"2.6.0","catalogProtocols":{"bundled":true,"builtin":["Toshiba 32 Bit","New 12 Bit",7]}}""")),
        )
    }

    @Test
    fun `an older hub gets none of his 17 Samsung KeyCodes and an update hint`() {
        val old = hubCatalogSupport(version("""{"version":"2.1.0"}"""))
        val names = supportedHubProtocolNames(Json.parseToJsonElement("""{"Protocols":[]}"""), old.builtin)!!
        val result = catalogRows(SAMSUNG_PKG, names, old.bundled)
        assertEquals(0, result.rows.size)
        assertEquals(listOf("Samsung 16 and 20 Bit"), result.missingProtocols)
        assertEquals(listOf("Samsung 16 and 20 Bit"), result.updateHubProtocols)
        assertEquals("0 importable · 17 skipped · missing on hub: Samsung 16 and 20 Bit", describeCatalogRows(result))
        val hint = missingProtocolsHint(result)
        assertTrue(hint, hint.contains("too old to add Samsung 16 and 20 Bit. Update the hub's software"))
        assertFalse(hint.contains("malformed"))

        val current = hubCatalogSupport(version("""{"version":"2.5.0"}"""))
        val ok = catalogRows(SAMSUNG_PKG, supportedHubProtocolNames(Json.parseToJsonElement("""{"Protocols":[]}"""), current.builtin)!!, current.bundled)
        assertEquals(17, ok.rows.size)
        assertEquals(emptyList<String>(), ok.updateHubProtocols)
    }

    @Test
    fun `missing protocol hint explains the exporter's protocol fetch`() {
        val listed = missingProtocolsHint(catalogRows(arcam(
            """{"status":"ok","detail":"4 protocol records on the account","account_add":{"status":"ok","detail":"3 reads"}}"""
        ), BUILTIN_HUB_PROTOCOLS))
        assertEquals(
            "This hub doesn't have the IR protocol Philips RC5 13 Bit Toggle, so it can't send those commands. " +
                "Logitech didn't provide it for this device, even with the device added to your Logitech account.",
            listed,
        )
        val failed = missingProtocolsHint(catalogRows(arcam("""{"status":"failed","detail":"HTTP 500"}"""), BUILTIN_HUB_PROTOCOLS))
        assertTrue(failed, failed.endsWith("Logitech didn't provide it (HTTP 500)."))
        val stale = missingProtocolsHint(catalogRows(arcam("""{"status":"ok","detail":"3 protocol records on the account"}"""), BUILTIN_HUB_PROTOCOLS))
        assertTrue(stale, stale.contains("Download the device from the Logitech catalog again"))
        val declined = missingProtocolsHint(catalogRows(arcam(
            """{"status":"ok","detail":"","account_add":{"status":"declined","detail":""}}"""
        ), BUILTIN_HUB_PROTOCOLS))
        assertTrue(declined, declined.endsWith(
            "It isn't on your Logitech account. Download the device again and allow Melodious to briefly add it to " +
                "your Logitech account; the protocol comes with it."
        ))
        val noHub = missingProtocolsHint(catalogRows(arcam(
            """{"status":"ok","detail":"","account_add":{"status":"no-hub","detail":""}}"""
        ), BUILTIN_HUB_PROTOCOLS))
        assertTrue(noHub, noHub.contains("no Harmony hub or remote registered") && noHub.endsWith("Nothing was added to your account."))
        for (hint in listOf(listed, failed, stale, declined, noHub)) {
            assertFalse(hint, Regex("IRDB|Flipper|[Ll]earn").containsMatchIn(hint))
        }
        assertEquals(
            missingProtocolsHint(listOf("Philips RC5 13 Bit Toggle")),
            missingProtocolsHint(catalogRows(arcam(null), BUILTIN_HUB_PROTOCOLS)),
        )
    }

    @Test
    fun `fetchNeededProtocols notes why a protocol is missing instead of carrying nothing`() = runBlocking {
        val commands = arcam(null).jsonObject["resources"]!!.jsonObject["global_language_commands"]
        val (none, okNote) = fetchNeededProtocols(commands, { setOf(PROTOCOL_LIST_OPERATION, "DeviceManager/GetCommands") }, { emptyList() })
        assertEquals(emptyList<JsonObject>(), none)
        assertEquals(JsonPrimitive("ok"), okNote["status"])
        assertEquals(JsonArray(listOf(JsonPrimitive("Philips RC5 13 Bit Toggle"))), okNote["missing"])
        assertEquals(JsonArray(listOf(JsonPrimitive(PROTOCOL_LIST_OPERATION))), okNote["operations"])

        val (_, absent) = fetchNeededProtocols(commands, { setOf("DeviceManager/GetCommands") }, { fail("not offered"); emptyList() })
        assertEquals(JsonPrimitive("not-offered"), absent["status"])

        val (_, failed) = fetchNeededProtocols(commands, { setOf(PROTOCOL_LIST_OPERATION) }, { throw CatalogError("ProtocolList failed with HTTP 500") })
        assertEquals(JsonPrimitive("failed"), failed["status"])
        assertEquals(JsonPrimitive("ProtocolList failed with HTTP 500"), failed["detail"])

        try {
            fetchNeededProtocols(commands, { setOf(PROTOCOL_LIST_OPERATION) }, { throw CatalogError("refused", accessDenied = true) })
            fail("access denied must propagate")
        } catch (e: CatalogError) {
            assertTrue(e.accessDenied)
        }
    }
}
