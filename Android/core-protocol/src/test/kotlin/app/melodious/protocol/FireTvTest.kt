package app.melodious.protocol

import app.melodious.protocol.model.DeviceCommand
import app.melodious.protocol.model.DeviceSettingsModel
import app.melodious.protocol.model.DeviceTouchScreen
import app.melodious.protocol.model.DeviceTouchScreens
import app.melodious.protocol.model.FixIt
import app.melodious.protocol.model.HubActivity
import app.melodious.protocol.model.HubConfigSnapshot
import app.melodious.protocol.model.HubDevice
import app.melodious.protocol.model.HubRole
import app.melodious.protocol.model.PowerType
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class FireTvTest {

    @Test
    fun `Fire TV is distinct from Home Assistant and network TV, has managed Touch screen, and supports discrete power`() {
        val fireTv = HubDevice(
            id = "39000060",
            name = "Den Fire TV",
            manufacturer = "Amazon",
            model = "Fire TV",
            type = "Television",
            transport = 64,
            commands = listOf(
                DeviceCommand(name = "PowerOn"),
                DeviceCommand(name = "PowerOff"),
                DeviceCommand(name = "VolumeUp"),
                DeviceCommand(name = "InputHdmi1"),
            ),
            autoDetectedId = "melodious-firetv-39000060",
        )
        val haTv = HubDevice(
            id = "39000001",
            name = "Den Fire TV (HA)",
            manufacturer = "Home Assistant",
            model = "Home Assistant device",
            type = "Home Appliance",
            transport = 64,
            commands = listOf(DeviceCommand(name = "PowerOff")),
            autoDetectedId = "melodious-ha-39000001",
        )

        assertTrue(fireTv.isFireTv)
        assertFalse(fireTv.isHomeAssistant)
        assertFalse(fireTv.isNetworkTv)
        assertFalse(fireTv.isWebOsTv)
        assertFalse(fireTv.isNetwork)
        assertTrue(haTv.isHomeAssistant)
        assertFalse(haTv.isFireTv)

        val deviceList = Json.decodeFromString<JsonObject>(
            """
            {"DevicesWithFeatures":[{
              "Device":{
                "Id-":39000060,
                "Name":"Den Fire TV",
                "Transport":64,
                "AutoDetectedDevice":{"Id":"melodious-firetv-39000060"}
              },
              "Commands":[
                {"Name":"PowerOn"},
                {"Name":"PowerOff"},
                {"Name":"VolumeUp"},
                {"Name":"InputHdmi1"}
              ],
              "DeviceFeatures":[{
                "__type":"PowerFeature",
                "PowerTypeId":1,
                "PowerOnActions":[{"__type":"IRPressAction","IRCommandName":"PowerOn"}],
                "PowerOffActions":[{"__type":"IRPressAction","IRCommandName":"PowerOff"}]
              }]
            }]}
            """.trimIndent(),
        )
        val activity = HubActivity(
            id = "901",
            name = "Watch Fire TV",
            displayName = "Watch Fire TV",
            type = 1,
            roles = listOf(HubRole(deviceId = "39000060", roleType = "DisplayActivityRole", powerOnOrder = 1)),
        )
        val snap = HubConfigSnapshot(
            revision = "rev-firetv-1",
            rawRoot = JsonObject(emptyMap()),
            activityList = JsonObject(emptyMap()),
            mapList = JsonObject(mapOf("ButtonMaps" to JsonArray(emptyList()))),
            functionList = JsonObject(emptyMap()),
            deviceList = deviceList,
            activities = listOf(activity),
            devices = listOf(fireTv, haTv),
        )

        assertEquals(DeviceTouchScreen.MANAGED, DeviceTouchScreens.state(snap, "39000060"))

        val entry = DeviceSettingsModel.deviceEntry(snap, "39000060")!!
        val settings = DeviceSettingsModel.read(entry)
        assertEquals(PowerType.DISCRETE, settings.powerType)
        assertEquals("PowerOn", settings.powerOn)
        assertEquals("PowerOff", settings.powerOff)
        assertTrue(DeviceSettingsModel.validate(settings, fireTv.commands.map { it.name }).isEmpty())

        val fixes = FixIt.devicesFor(
            activity = activity,
            devices = listOf(fireTv),
            roleLabel = { "Displays video" },
            powerOverrides = mapOf("39000060" to settings),
        )
        assertEquals(1, fixes.size)
        assertEquals("PowerOn", fixes.first().powerOn?.name)
    }
}
