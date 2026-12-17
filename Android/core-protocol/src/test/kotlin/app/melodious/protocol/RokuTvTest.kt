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

class RokuTvTest {

    @Test
    fun `a Melodious Roku is distinct from Home Assistant and stock network devices, has a managed Touch screen, and supports discrete power`() {
        val roku = HubDevice(
            id = "39000060",
            name = "Living Room Roku",
            manufacturer = "Roku",
            model = "Roku",
            type = "Television",
            transport = 64,
            commands = listOf(
                DeviceCommand(name = "PowerOn"),
                DeviceCommand(name = "PowerOff"),
                DeviceCommand(name = "Home"),
                DeviceCommand(name = "Input HDMI 1"),
                DeviceCommand(name = "App Netflix"),
            ),
            autoDetectedId = "melodious-roku-39000060",
        )
        val stockRoku = HubDevice(
            id = "39000061",
            name = "Bedroom Roku (stock)",
            manufacturer = "Roku",
            model = "Roku",
            type = "Television",
            transport = 64,
            commands = listOf(DeviceCommand(name = "PowerOff")),
            autoDetectedId = "",
        )

        assertTrue(roku.isRokuTv)
        assertFalse(roku.isHomeAssistant)
        assertFalse(roku.isNetworkTv)
        assertFalse(roku.isWebOsTv)
        assertFalse(roku.isSwitch2Wake)
        assertFalse(roku.isBluetoothHid)
        assertFalse(roku.isNetwork)

        // Coexistence: a stock-config Roku stays a plain network device.
        assertFalse(stockRoku.isRokuTv)
        assertTrue(stockRoku.isNetwork)

        val deviceList = Json.decodeFromString<JsonObject>(
            """
            {"DevicesWithFeatures":[{
              "Device":{
                "Id-":39000060,
                "Name":"Living Room Roku",
                "Transport":64,
                "AutoDetectedDevice":{"Id":"melodious-roku-39000060"}
              },
              "Commands":[
                {"Name":"PowerOn"},
                {"Name":"PowerOff"},
                {"Name":"Home"},
                {"Name":"Input HDMI 1"},
                {"Name":"App Netflix"}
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
            name = "Watch Roku",
            displayName = "Watch Roku",
            type = 1,
            roles = listOf(HubRole(deviceId = "39000060", roleType = "DisplayActivityRole", powerOnOrder = 1)),
        )
        val snap = HubConfigSnapshot(
            revision = "rev-roku-1",
            rawRoot = JsonObject(emptyMap()),
            activityList = JsonObject(emptyMap()),
            mapList = JsonObject(mapOf("ButtonMaps" to JsonArray(emptyList()))),
            functionList = JsonObject(emptyMap()),
            deviceList = deviceList,
            activities = listOf(activity),
            devices = listOf(roku, stockRoku),
        )

        assertEquals(DeviceTouchScreen.MANAGED, DeviceTouchScreens.state(snap, "39000060"))

        val entry = DeviceSettingsModel.deviceEntry(snap, "39000060")!!
        val settings = DeviceSettingsModel.read(entry)
        assertEquals(PowerType.DISCRETE, settings.powerType)
        assertEquals("PowerOn", settings.powerOn)
        assertEquals("PowerOff", settings.powerOff)
        assertTrue(DeviceSettingsModel.validate(settings, roku.commands.map { it.name }).isEmpty())

        val fixes = FixIt.devicesFor(
            activity = activity,
            devices = listOf(roku),
            roleLabel = { "Displays video" },
            powerOverrides = mapOf("39000060" to settings),
        )
        assertEquals(1, fixes.size)
        assertEquals("PowerOn", fixes.first().powerOn?.name)
    }
}
