package app.melodious.protocol

import app.melodious.protocol.model.DeviceTouchScreen
import app.melodious.protocol.model.DeviceTouchScreens
import app.melodious.protocol.model.HubConfigSnapshot
import app.melodious.protocol.rest.CodexHubRestClient
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Test

/** Same cases as the web UI's touchScreenState tests in ir-model.test.mjs. */
class DeviceTouchScreenTest {
    private fun touchMap(identifier: String, mapId: Long, surface: String = "14551427", remote: String = "12345678") =
        """{"ButtonMapIdentifier":"$identifier","ButtonMapId-":$mapId,"SurfaceId-":$surface,"RemoteId-":$remote}"""

    private fun pairedRemotes(vararg slots: String) = CodexHubRestClient.extractPairedRemoteEquadIds(
        Json.parseToJsonElement("""{"code":200,"data":{"Devices":[${slots.joinToString(",")}]}}""")
    )

    private val ultimate = pairedRemotes("""{"EquadID":16417,"DeviceIndex":1,"SkinId":102}""")

    private val devices = """{"DevicesWithFeatures":[{"Device":{"Id-":1}},{"Device":{"Id-":2}},{"Device":{"Id-":3}},
        {"Device":{"Id-":4,"AutoDetectedDevice":{"Id":"melodious-ha-4"}}}]}"""

    private fun snapshot(maps: List<String>): HubConfigSnapshot {
        val empty = JsonObject(emptyMap())
        return HubConfigSnapshot(
            revision = "r1",
            rawRoot = empty,
            activityList = empty,
            mapList = Json.parseToJsonElement("""{"ButtonMaps":[${maps.joinToString(",")}]}""").jsonObject,
            functionList = empty,
            deviceList = Json.parseToJsonElement(devices).jsonObject,
            activities = emptyList(),
            devices = emptyList(),
        )
    }

    private val withTouch = snapshot(
        listOf(touchMap("16417Device1", 46597140), touchMap("16417Device2", 52944100), touchMap("16417Activity9", 52944093))
    )

    @Test
    fun `tells Logitech's screens from ones made on the hub`() {
        assertEquals(DeviceTouchScreen.LOGITECH, DeviceTouchScreens.state(withTouch, "1"))
        assertEquals(DeviceTouchScreen.MADE, DeviceTouchScreens.state(withTouch, "2"))
        assertEquals(DeviceTouchScreen.LOGITECH, DeviceTouchScreens.state(withTouch, "1", ultimate))
        assertEquals(DeviceTouchScreen.MADE, DeviceTouchScreens.state(withTouch, "2", ultimate))
    }

    @Test
    fun `offers a screen when the hub has a Touch and the device has none`() {
        assertEquals(DeviceTouchScreen.NONE, DeviceTouchScreens.state(withTouch, "3"))
    }

    @Test
    fun `leaves Home Assistant devices to the device set`() {
        assertEquals(DeviceTouchScreen.MANAGED, DeviceTouchScreens.state(withTouch, "4"))
    }

    @Test
    fun `offers a screen for a paired Ultimate with no maps`() {
        assertEquals(DeviceTouchScreen.NONE, DeviceTouchScreens.state(snapshot(emptyList()), "3", ultimate))
    }

    @Test
    fun `offers a screen for a paired Ultimate with only null-id activity maps`() {
        val config = snapshot(listOf(touchMap("16417Activity9", 52944093, surface = "null", remote = "null")))
        assertEquals(DeviceTouchScreen.NONE, DeviceTouchScreens.state(config, "3", ultimate))
    }

    @Test
    fun `does not offer a screen if no screen remote occupies a paired slot`() {
        val remotes = pairedRemotes(
            """{"EquadID":16417,"DeviceIndex":0,"SkinId":102}""",
            """{"EquadID":"16414","DeviceIndex":"1","SkinId":"120"}""",
        )
        assertEquals(DeviceTouchScreen.NO_TOUCH, DeviceTouchScreens.state(snapshot(emptyList()), "3", remotes))
    }

    @Test
    fun `offers nothing on a hub without a Touch screen to copy`() {
        assertEquals(DeviceTouchScreen.NO_TOUCH, DeviceTouchScreens.state(snapshot(listOf(touchMap("16414Root", 40550459))), "3"))
        assertEquals(
            DeviceTouchScreen.NO_TOUCH,
            DeviceTouchScreens.state(snapshot(listOf(touchMap("16417Activity9", 52944093, surface = "null"))), "3"),
        )
    }

    @Test
    fun `the request names the device first`() {
        assertEquals("""{"deviceId":"40000001","remove":true}""", DeviceTouchScreens.requestBody("40000001", remove = true).toString())
    }

    @Test
    fun `reads the assignments and clears from the device MapList`() {
        val config = snapshot(listOf("""
            {"ButtonMapIdentifier":"16417Device2","ButtonMapId-":52944100,
             "MelodiousDeviceKeyOverrides":{"Menu":"Hdmi1","DVR":false},
             "Buttons":[
                {"__type":"HardRemoteButton","ButtonKey":"Menu","ButtonAction":{"DeviceId-":2,"CommandName":"Hdmi1"}},
                {"__type":"HardRemoteButton","ButtonKey":"VolumeUp","ButtonAction":{"DeviceId-":2,"CommandName":"VolUp"}},
                {"__type":"HardRemoteButton","ButtonKey":"Info","ButtonAction":{"DeviceId-":1,"CommandName":"OtherDevice"}}]}
        """.trimIndent()))
        val keys = DeviceTouchScreens.keyRows(config, "2").associateBy { it.key }
        assertEquals(DeviceTouchScreen.MADE, DeviceTouchScreens.state(config, "2"))
        assertEquals(27, keys.size)
        assertEquals("Hdmi1", keys.getValue("Menu").command)
        assertEquals(true, keys.getValue("Menu").overridden)
        assertEquals(null, keys.getValue("DVR").command)
        assertEquals(true, keys.getValue("DVR").overridden)
        assertEquals("VolUp", keys.getValue("VolumeUp").command)
        assertEquals(false, keys.getValue("VolumeUp").overridden)
        assertEquals(null, keys.getValue("Info").command)
        assertEquals("Home", keys.getValue("Home").label)
    }

    @Test
    fun `serializes an edit and a reset as separate device screen requests`() {
        assertEquals(
            """{"deviceId":"40000001","hardKeys":{"Menu":{"command":"Hdmi1"},"Info":{"clear":true}}}""",
            DeviceTouchScreens.keyRequestBody("40000001", linkedMapOf("Menu" to "Hdmi1", "Info" to null), reset = false).toString(),
        )
        assertEquals(
            """{"deviceId":"40000001","resetKeys":true}""",
            DeviceTouchScreens.keyRequestBody("40000001", emptyMap(), reset = true).toString(),
        )
    }
}
