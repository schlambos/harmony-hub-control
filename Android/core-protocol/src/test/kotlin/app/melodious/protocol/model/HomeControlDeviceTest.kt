package app.melodious.protocol.model

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The Devices page's "Home control (added in the Logitech app)" group (#352): what the hub's
 * `GET /api/home-control/devices` answer becomes, and the confirm sheet's text.
 */
class HomeControlDeviceTest {

    private val parser = Json { ignoreUnknownKeys = true; isLenient = true }

    private fun parse(text: String) = parser.parseToJsonElement(text).jsonObject

    // Hub 1's real answer shape: a lamp on a Hue bridge with one Ha binding, one activity start
    // step and its LIGHTS group.
    private val lamp = parse(
        """
        {"ok":true,"localOnly":true,"devices":[{
          "id":"hue-00:17:88:01:0d:67:e5:c8-0b",
          "name":"Living Room Lamp",
          "type":"lamp",
          "manufacturer":"Philips",
          "model":"LCA007",
          "gatewayId":"2f402f80-da50-11e1-9b23-0017884d56a3",
          "gatewayName":"Philips hue (192.168.0.247:80)",
          "gatewayLastDevice":false,
          "alsoClears":["Ha2 on the Elite",
                        "the Watch TV start step that turns on Living Room Lamp",
                        "the LIGHTS group"]
        }]}
        """.trimIndent()
    )

    @Test
    fun `reads the hub's list in its own order`() {
        val devices = HomeControlDevice.fromAnswer(lamp)
        assertEquals(1, devices.size)
        val device = devices.first()
        assertEquals("hue-00:17:88:01:0d:67:e5:c8-0b", device.id)
        assertEquals("Living Room Lamp", device.name)
        assertEquals("lamp", device.type)
        assertEquals("Philips hue (192.168.0.247:80)", device.gatewayName)
        assertEquals(false, device.gatewayLastDevice)
        assertEquals(
            listOf(
                "Ha2 on the Elite",
                "the Watch TV start step that turns on Living Room Lamp",
                "the LIGHTS group",
            ),
            device.alsoClears,
        )
    }

    @Test
    fun `is empty for a hub that answers an older shape or nothing`() {
        assertTrue(HomeControlDevice.fromAnswer(null).isEmpty())
        assertTrue(HomeControlDevice.fromAnswer(parse("""{"ok":true}""")).isEmpty())
        assertTrue(HomeControlDevice.fromAnswer(parse("""{"ok":true,"devices":"none"}""")).isEmpty())
        assertTrue(
            HomeControlDevice.fromAnswer(parse("""{"ok":false,"error":"nope","devices":[]}""")).isEmpty()
        )
    }

    @Test
    fun `drops a device with no usable id`() {
        val answer = parse("""{"devices":[{"name":"no id"},{"id":"","name":"blank"},{"id":"hue-b"}]}""")
        assertEquals(listOf("hue-b"), HomeControlDevice.fromAnswer(answer).map { it.id })
    }

    @Test
    fun `subtitle says what it is and which bridge it is on`() {
        assertEquals(
            "Light · Philips LCA007 · on Philips hue (192.168.0.247:80)",
            HomeControlDevice.fromAnswer(lamp).first().subtitle,
        )
    }

    @Test
    fun `subtitle names a scene and a plug, and leaves out what the hub did not send`() {
        val scene = HomeControlDevice.fromAnswer(
            parse("""{"devices":[{"id":"s","type":"extScene","name":"Movie Time"}]}""")
        ).first()
        assertEquals("Scene", scene.subtitle)
        val plug = HomeControlDevice.fromAnswer(
            parse("""{"devices":[{"id":"p","type":"plug","name":"Desk"}]}""")
        ).first()
        assertEquals("Plug", plug.subtitle)
        val bare = HomeControlDevice.fromAnswer(parse("""{"devices":[{"id":"x"}]}""")).first()
        assertEquals("Device", bare.subtitle)
        assertEquals("x", bare.name)
    }

    @Test
    fun `confirm text names what else goes`() {
        assertEquals(
            "Remove Living Room Lamp from this hub? You can add it back from this list afterwards. " +
                "Also clears: Ha2 on the Elite, " +
                "the Watch TV start step that turns on Living Room Lamp, the LIGHTS group.",
            HomeControlDevice.fromAnswer(lamp).first().confirmText,
        )
    }

    @Test
    fun `confirm text says plainly when nothing else refers to the device`() {
        val device = HomeControlDevice.fromAnswer(
            parse("""{"devices":[{"id":"x","name":"Kitchen Lamp","alsoClears":[]}]}""")
        ).first()
        assertEquals(
            "Remove Kitchen Lamp from this hub? You can add it back from this list afterwards. Nothing else refers to it.",
            device.confirmText,
        )
    }

    @Test
    fun `confirm text ignores blank or non-string entries`() {
        val device = HomeControlDevice.fromAnswer(
            parse("""{"devices":[{"id":"x","name":"N","alsoClears":["",null,3,"the LIGHTS group"]}]}""")
        ).first()
        assertEquals(
            "Remove N from this hub? You can add it back from this list afterwards. Also clears: the LIGHTS group.",
            device.confirmText,
        )
    }

    @Test
    fun `group note says a removal sticks even when the bridge reports the device again (#504)`() {
        val device = HomeControlDevice.fromAnswer(lamp).first()
        val note = HomeControlDevice.groupNote(listOf(device))
        assertTrue(note.contains("clears every reference to it"))
        assertTrue(note.contains("keeps it removed even when its bridge reports it again after a restart"))
        assertTrue(note.contains("Add back brings a removed device back"))
        assertTrue(!note.contains("adds it back the next time"))
    }

    @Test
    fun `group note says the same when a removal takes the bridge too`() {
        val last = HomeControlDevice.fromAnswer(
            parse("""{"devices":[{"id":"x","name":"Only","gatewayLastDevice":true}]}""")
        ).first()
        assertTrue(last.gatewayLastDevice)
        val note = HomeControlDevice.groupNote(listOf(last))
        assertTrue(note.contains("clears every reference to it"))
        assertTrue(note.contains("keeps it removed even when its bridge reports it again"))
    }

    @Test
    fun `a removed device reads as ignored and says so in its subtitle (#504)`() {
        val device = HomeControlDevice.fromAnswer(
            parse("""{"devices":[{"id":"x","name":"Lamp","type":"lamp","ignored":true}]}""")
        ).first()
        assertTrue(device.ignored)
        assertEquals("Light · removed", device.subtitle)
        assertTrue(!HomeControlDevice.fromAnswer(lamp).first().ignored)
    }

    @Test
    fun `group note is empty when there is nothing to show`() {
        assertEquals("", HomeControlDevice.groupNote(emptyList()))
    }

    @Test
    fun `group label matches the web app's`() {
        assertEquals("Home control (added in the Logitech app)", HomeControlDevice.GROUP_LABEL)
    }
}
