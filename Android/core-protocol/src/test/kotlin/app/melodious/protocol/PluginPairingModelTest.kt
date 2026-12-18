package app.melodious.protocol

import app.melodious.protocol.model.PluginPairingModel
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class PluginPairingModelTest {
    @Test
    fun `radio capability is explicit and other plugins are unchanged`() {
        val wii = Json.decodeFromString<JsonObject>("""{"capabilities":["radio","pairing","vault","state"]}""")
        val lan = Json.decodeFromString<JsonObject>("""{"capabilities":["lan","state"]}""")
        assertTrue(PluginPairingModel.usesRadio(wii))
        assertFalse(PluginPairingModel.usesRadio(lan))
        assertEquals("Uses the hub's Bluetooth radio", PluginPairingModel.RADIO_NOTICE)
    }

    @Test
    fun `pair progress and success values are display ready`() {
        val searching = PluginPairingModel.view(Json.decodeFromString("""{"result":{"state":"searching","sessionId":"pair1"}}"""))
        assertEquals("searching", searching.state)
        assertFalse(searching.done)
        assertEquals("Searching for the console…", searching.message)

        val success = PluginPairingModel.view(Json.decodeFromString(
            """{"result":{"state":"success","sessionId":"pair1","deviceId":"wii1","settings":{"values":{"mac":"AA:BB:CC:11:22:33"}}}}""",
        ))
        assertTrue(success.done)
        assertTrue(success.ok)
        assertEquals("AA:BB:CC:11:22:33", (success.values["mac"] as kotlinx.serialization.json.JsonPrimitive).content)
    }

    @Test
    fun `refused pair keeps the plain hub error`() {
        val view = PluginPairingModel.view(Json.decodeFromString(
            """{"result":{"state":"error","error":"The Wii refused pairing. Keep it in SYNC mode and try again."}}""",
        ))
        assertTrue(view.done)
        assertFalse(view.ok)
        assertEquals("The Wii refused pairing. Keep it in SYNC mode and try again.", view.message)
    }

    @Test
    fun `manifest supplies generic instruction and action label`() {
        val type = Json.decodeFromString<JsonObject>(
            """{"pairing":{"instruction":"Put the Wii in SYNC mode, then choose Find console.","actionLabel":"Find console"}}""",
        )
        assertEquals("Put the Wii in SYNC mode, then choose Find console.", PluginPairingModel.instruction(type))
        assertEquals("Find console", PluginPairingModel.actionLabel(type))
    }
}
