package app.melodious.protocol

import app.melodious.protocol.model.DeviceScreenRow
import app.melodious.protocol.model.DeviceTouchScreens
import app.melodious.protocol.model.HubConfigSnapshot
import app.melodious.protocol.model.ScreenIcons
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Device-screen rows and on-screen button icons (#310). Same rules as the web UI's
 * device-screen-rows.test.mjs; the body asserted here is the one the C route accepts
 * (tools/device-screen-rows-test/test_device_screen_rows.c).
 */
class DeviceScreenRowsTest {
    private fun snapshot(maps: List<String>, devices: String): HubConfigSnapshot {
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

    private val devices = """{"DevicesWithFeatures":[{"Device":{"Id-":100,"Name":"Amp"},
        "Commands":[{"Name":"InputTv"},{"Name":"PowerToggle"},{"Name":"DmRewind"},{"Name":"VolumeUp"},{"Name":"2"}]}]}"""

    private val screen = """
        {"ButtonMapIdentifier":"16417Device100","ButtonMapId-":52944094,
         "MelodiousDeviceHiddenRows":{"dmrewind":{"hidden":true,"text":"Rew","functionId":131,"index":2}},
         "Buttons":[
            {"__type":"SoftRemoteButton","ButtonId":1,"TextOnRemote":"TV","MenuItem":{"IndexInMenu":0},
             "ButtonAction":{"__type":"ButtonCommandAction","DeviceId-":100,"CommandName":"InputTv","FunctionId-":88}},
            {"__type":"SoftRemoteButton","ButtonId":2,"TextOnRemote":"Power","MenuItem":{"IndexInMenu":1},
             "ButtonAction":{"__type":"ButtonCommandAction","DeviceId-":100,"CommandName":"PowerToggle","FunctionId-":116}},
            {"__type":"HardRemoteButton","ButtonId":3,"ButtonKey":"VolumeUp",
             "ButtonAction":{"__type":"ButtonCommandAction","DeviceId-":100,"CommandName":"VolumeUp"}}]}
    """.trimIndent()

    @Test
    fun `reads the rows on the screen in slot order, and the hidden ones after them`() {
        val rows = DeviceTouchScreens.rows(snapshot(listOf(screen), devices), "100")
        assertEquals(
            listOf(
                DeviceScreenRow("InputTv", "TV", 88, 0, false),
                DeviceScreenRow("PowerToggle", "Power", 116, 1, false),
                DeviceScreenRow("DmRewind", "Rew", 131, 2, true),
            ),
            rows,
        )
    }

    @Test
    fun `leaves out a hidden row whose command the device no longer has`() {
        val fewer = """{"DevicesWithFeatures":[{"Device":{"Id-":100},"Commands":[{"Name":"InputTv"},{"Name":"PowerToggle"}]}]}"""
        val rows = DeviceTouchScreens.rows(snapshot(listOf(screen), fewer), "100")
        assertEquals(listOf("InputTv", "PowerToggle"), rows.map { it.commandName })
    }

    @Test
    fun `posts every row it shows, with a place for each visible one`() {
        val rows = DeviceTouchScreens.rows(snapshot(listOf(screen), devices), "100")
        assertEquals(
            """{"deviceId":"12345678","rows":[""" +
                """{"commandName":"InputTv","text":"TV","functionId":88,"hidden":false,"index":0},""" +
                """{"commandName":"PowerToggle","text":"Power","functionId":116,"hidden":false,"index":1},""" +
                """{"commandName":"DmRewind","text":"Rew","functionId":131,"hidden":true}]}""",
            DeviceTouchScreens.rowRequestBody("12345678", rows).toString(),
        )
    }

    @Test
    fun `reordering renumbers the visible rows`() {
        val rows = DeviceTouchScreens.rows(snapshot(listOf(screen), devices), "100")
        val moved = listOf(rows[1], rows[0], rows[2])
        val body = DeviceTouchScreens.rowRequestBody("12345678", moved).toString()
        assertTrue(body.contains("\"commandName\":\"PowerToggle\",\"text\":\"Power\",\"functionId\":116,\"hidden\":false,\"index\":0"))
        assertTrue(body.contains("\"commandName\":\"InputTv\",\"text\":\"TV\",\"functionId\":88,\"hidden\":false,\"index\":1"))
        assertTrue(body.endsWith("\"commandName\":\"DmRewind\",\"text\":\"Rew\",\"functionId\":131,\"hidden\":true}]}"))
    }

    @Test
    fun `keeps number-pad digits and the 123 client row out of ordinary row editing`() {
        val padded = """
            {"ButtonMapIdentifier":"16417Device100","ButtonMapId-":52944094,
             "MelodiousDeviceHiddenRows":{"2":{"hidden":true,"pad":1}},
             "Buttons":[
                {"__type":"SoftRemoteButton","FunctionGroupType":0,"TextOnRemote":"TV",
                 "MenuItem":{"IndexInMenu":0},"ButtonAction":{"CommandName":"InputTv","FunctionId-":88}},
                {"__type":"SoftRemoteButton","FunctionGroupType":2,"TextOnRemote":"1",
                 "MenuItem":{"IndexInMenu":0},"ButtonAction":{"CommandName":"1","FunctionId-":20}},
                {"__type":"SoftRemoteButton","FunctionGroupType":36,"TextOnRemote":"123",
                 "MenuItem":{"IndexInMenu":1},"ButtonAction":{"__type":"ButtonClientAction","ActionName":"Numpad"}},
                {"__type":"SoftRemoteButton","FunctionGroupType":0,"TextOnRemote":"Power",
                 "MenuItem":{"IndexInMenu":2},"ButtonAction":{"CommandName":"PowerToggle","FunctionId-":116}}]}
        """.trimIndent()
        val rows = DeviceTouchScreens.rows(snapshot(listOf(padded), devices), "100")
        assertEquals(listOf("InputTv" to 0, "PowerToggle" to 2), rows.map { it.commandName to it.index })
    }

    @Test
    fun `clamps a function ID the hub would refuse`() {
        val body = DeviceTouchScreens.rowRequestBody("1", listOf(DeviceScreenRow("InputTv", "TV", 999))).toString()
        assertTrue(body.contains("\"functionId\":300"))
    }

    @Test
    fun `lists the 98 icons the Elite draws, each with a description`() {
        assertEquals(98, ScreenIcons.ALL.size)
        assertEquals(98, ScreenIcons.ALL.map { it.id }.toSet().size)
        for (icon in ScreenIcons.ALL) {
            assertTrue("${icon.id} is outside the tested range", icon.id in 1..270)
            assertTrue(icon.name.isNotEmpty())
            assertTrue(icon.mark.isNotEmpty())
        }
        assertEquals("House", ScreenIcons.byId(195)?.name)
        assertNull(ScreenIcons.byId(238))
        assertNull(ScreenIcons.byId(999))
        assertEquals(listOf(195), ScreenIcons.search("195").map { it.id })
        assertTrue(ScreenIcons.search("power").size >= 3)
        assertEquals(98, ScreenIcons.search("").size)
        assertEquals(300, ScreenIcons.clean(999))
        assertEquals(0, ScreenIcons.clean(-1))
    }
}
