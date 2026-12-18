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

class SonosSpeakerTest {

    @Test
    fun `a Melodious Sonos speaker is distinct from Home Assistant and stock network devices, has a managed Touch screen, and supports discrete power`() {
        val sonos = HubDevice(
            id = "39000070",
            name = "Kitchen Sonos",
            manufacturer = "Sonos",
            model = "Sonos speaker",
            type = "Speaker",
            transport = 64,
            commands = listOf(
                DeviceCommand(name = "Play"),
                DeviceCommand(name = "Stop"),
                DeviceCommand(name = "VolumeUp"),
                DeviceCommand(name = "InputTv"),
                DeviceCommand(name = "Favourite BBC Radio 2"),
            ),
            autoDetectedId = "melodious-sonos-39000070",
        )
        val stockSonos = HubDevice(
            id = "39000071",
            name = "Hall Sonos (stock)",
            manufacturer = "Sonos",
            model = "Sonos speaker",
            type = "Speaker",
            transport = 64,
            commands = listOf(DeviceCommand(name = "Play")),
            autoDetectedId = "",
        )

        assertTrue(sonos.isSonosSpeaker)
        assertFalse(sonos.isHomeAssistant)
        assertFalse(sonos.isNetworkTv)
        assertFalse(sonos.isWebOsTv)
        assertFalse(sonos.isFireTv)
        assertFalse(sonos.isSwitch2Wake)
        assertFalse(sonos.isBluetoothHid)
        assertFalse(sonos.isNetwork)

        // Coexistence: a stock-config Sonos stays a plain network device.
        assertFalse(stockSonos.isSonosSpeaker)
        assertTrue(stockSonos.isNetwork)

        val deviceList = Json.decodeFromString<JsonObject>(
            """
            {"DevicesWithFeatures":[{
              "Device":{
                "Id-":39000070,
                "Name":"Kitchen Sonos",
                "Transport":64,
                "AutoDetectedDevice":{"Id":"melodious-sonos-39000070"}
              },
              "Commands":[
                {"Name":"Play"},
                {"Name":"Stop"},
                {"Name":"VolumeUp"},
                {"Name":"InputTv"},
                {"Name":"Favourite BBC Radio 2"}
              ],
              "DeviceFeatures":[{
                "__type":"PowerFeature",
                "PowerTypeId":1,
                "PowerOnActions":[{"__type":"IRPressAction","IRCommandName":"Play"}],
                "PowerOffActions":[{"__type":"IRPressAction","IRCommandName":"Stop"}]
              }]
            }]}
            """.trimIndent(),
        )
        val activity = HubActivity(
            id = "903",
            name = "Listen to Sonos",
            displayName = "Listen to Sonos",
            type = 1,
            roles = listOf(HubRole(deviceId = "39000070", roleType = "DisplayActivityRole", powerOnOrder = 1)),
        )
        val snap = HubConfigSnapshot(
            revision = "rev-sonos-1",
            rawRoot = JsonObject(emptyMap()),
            activityList = JsonObject(emptyMap()),
            mapList = JsonObject(mapOf("ButtonMaps" to JsonArray(emptyList()))),
            functionList = JsonObject(emptyMap()),
            deviceList = deviceList,
            activities = listOf(activity),
            devices = listOf(sonos, stockSonos),
        )

        assertEquals(DeviceTouchScreen.MANAGED, DeviceTouchScreens.state(snap, "39000070"))

        val entry = DeviceSettingsModel.deviceEntry(snap, "39000070")!!
        val settings = DeviceSettingsModel.read(entry)
        assertEquals(PowerType.DISCRETE, settings.powerType)
        assertEquals("Play", settings.powerOn)
        assertEquals("Stop", settings.powerOff)
        assertTrue(DeviceSettingsModel.validate(settings, sonos.commands.map { it.name }).isEmpty())

        val fixes = FixIt.devicesFor(
            activity = activity,
            devices = listOf(sonos),
            roleLabel = { "Displays video" },
            powerOverrides = mapOf("39000070" to settings),
        )
        assertEquals(1, fixes.size)
        assertEquals("Play", fixes.first().powerOn?.name)
    }
}
