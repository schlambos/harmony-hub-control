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

class DenonTest {

    @Test
    fun `Denon receiver is distinct from Home Assistant, network TV and Fire TV, has managed Touch screen, and supports discrete power`() {
        val receiver = HubDevice(
            id = "39000070",
            name = "Cinema",
            manufacturer = "Denon",
            model = "AVR-X3800H",
            type = "Home Appliance",
            transport = 64,
            commands = listOf(
                DeviceCommand(name = "PowerOn"),
                DeviceCommand(name = "PowerOff"),
                DeviceCommand(name = "VolumeUp"),
                DeviceCommand(name = "Input Apple TV"),
                DeviceCommand(name = "Zone2PowerOn"),
            ),
            autoDetectedId = "melodious-denonavr-39000070",
        )
        val heos = HubDevice(
            id = "39000071",
            name = "Living Room",
            manufacturer = "HEOS",
            model = "HEOS 7",
            type = "Home Appliance",
            transport = 64,
            commands = listOf(
                DeviceCommand(name = "Play"),
                DeviceCommand(name = "Stop"),
                DeviceCommand(name = "Preset1"),
                DeviceCommand(name = "Favourite Jazz FM"),
            ),
            autoDetectedId = "melodious-heos-39000071",
        )
        val haTv = HubDevice(
            id = "39000001",
            name = "Cinema (HA)",
            manufacturer = "Home Assistant",
            model = "Home Assistant device",
            type = "Home Appliance",
            transport = 64,
            commands = listOf(DeviceCommand(name = "PowerOff")),
            autoDetectedId = "melodious-ha-39000001",
        )

        assertTrue(receiver.isDenonReceiver)
        assertTrue(receiver.isDenonDevice)
        assertFalse(receiver.isDenonHeos)
        assertFalse(receiver.isFireTv)
        assertFalse(receiver.isHomeAssistant)
        assertFalse(receiver.isNetworkTv)
        assertFalse(receiver.isWebOsTv)
        assertFalse(receiver.isNetwork)
        assertTrue(heos.isDenonHeos)
        assertTrue(heos.isDenonDevice)
        assertFalse(heos.isDenonReceiver)
        assertFalse(heos.isHomeAssistant)
        assertFalse(heos.isNetwork)
        assertTrue(haTv.isHomeAssistant)
        assertFalse(haTv.isDenonDevice)

        val deviceList = Json.decodeFromString<JsonObject>(
            """
            {"DevicesWithFeatures":[{
              "Device":{
                "Id-":39000070,
                "Name":"Cinema",
                "Transport":64,
                "AutoDetectedDevice":{"Id":"melodious-denonavr-39000070"}
              },
              "Commands":[
                {"Name":"PowerOn"},
                {"Name":"PowerOff"},
                {"Name":"VolumeUp"},
                {"Name":"Input Apple TV"},
                {"Name":"Zone2PowerOn"}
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
            id = "902",
            name = "Watch a film",
            displayName = "Watch a film",
            type = 1,
            roles = listOf(HubRole(deviceId = "39000070", roleType = "DisplayActivityRole", powerOnOrder = 1)),
        )
        val snap = HubConfigSnapshot(
            revision = "rev-denon-1",
            rawRoot = JsonObject(emptyMap()),
            activityList = JsonObject(emptyMap()),
            mapList = JsonObject(mapOf("ButtonMaps" to JsonArray(emptyList()))),
            functionList = JsonObject(emptyMap()),
            deviceList = deviceList,
            activities = listOf(activity),
            devices = listOf(receiver, heos, haTv),
        )

        assertEquals(DeviceTouchScreen.MANAGED, DeviceTouchScreens.state(snap, "39000070"))

        val entry = DeviceSettingsModel.deviceEntry(snap, "39000070")!!
        val settings = DeviceSettingsModel.read(entry)
        assertEquals(PowerType.DISCRETE, settings.powerType)
        assertEquals("PowerOn", settings.powerOn)
        assertEquals("PowerOff", settings.powerOff)
        assertTrue(DeviceSettingsModel.validate(settings, receiver.commands.map { it.name }).isEmpty())

        val fixes = FixIt.devicesFor(
            activity = activity,
            devices = listOf(receiver),
            roleLabel = { "Plays sound" },
            powerOverrides = mapOf("39000070" to settings),
        )
        assertEquals(1, fixes.size)
        assertEquals("PowerOn", fixes.first().powerOn?.name)
    }
}
