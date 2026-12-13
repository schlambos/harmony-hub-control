package app.melodious.protocol

import app.melodious.protocol.model.DeviceCommand
import app.melodious.protocol.model.DeviceSettingsModel
import app.melodious.protocol.model.DeviceTouchScreen
import app.melodious.protocol.model.DeviceTouchScreens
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

class SamsungTvTest {

    @Test
    fun `Samsung Tizen TV is distinct from other IP TVs, has managed Touch screen, and supports discrete power`() {
        val samsung = HubDevice(
            id = "39000060",
            name = "Living Room Samsung",
            manufacturer = "Samsung",
            model = "Samsung Tizen TV",
            type = "Home Appliance",
            transport = 64,
            commands = listOf(
                DeviceCommand(name = "Power On"),
                DeviceCommand(name = "Power Off"),
                DeviceCommand(name = "Volume Up"),
                DeviceCommand(name = "Input HDMI 1"),
                DeviceCommand(name = "Input TV"),
            ),
            autoDetectedId = "melodious-plugin-com.melodious.samsung:samsung0123abcd",
        )
        val webos = HubDevice(
            id = "39000050",
            name = "Living Room LG",
            manufacturer = "LG",
            model = "webOS TV",
            type = "Television",
            transport = 64,
            commands = listOf(DeviceCommand(name = "PowerOn")),
            autoDetectedId = "melodious-webos-39000050",
        )

        assertTrue(samsung.isSamsungTv)
        assertFalse(samsung.isHomeAssistant)
        assertFalse(samsung.isNetworkTv)
        assertFalse(samsung.isWebOsTv)
        assertFalse(samsung.isSwitch2Wake)
        assertFalse(samsung.isBluetoothHid)
        assertFalse(webos.isSamsungTv)

        val deviceList = Json.decodeFromString<JsonObject>(
            """
            {"DevicesWithFeatures":[{
              "Device":{
                "Id-":39000060,
                "Name":"Living Room Samsung",
                "Transport":64,
                "AutoDetectedDevice":{"Id":"melodious-plugin-com.melodious.samsung:samsung0123abcd"}
              },
              "Commands":[
                {"Name":"Power On"},
                {"Name":"Power Off"},
                {"Name":"Volume Up"},
                {"Name":"Input HDMI 1"},
                {"Name":"Input TV"}
              ],
              "DeviceFeatures":[{
                "__type":"PowerFeature",
                "PowerTypeId":1,
                "PowerOnActions":[{"__type":"IRPressAction","IRCommandName":"Power On"}],
                "PowerOffActions":[{"__type":"IRPressAction","IRCommandName":"Power Off"}]
              }]
            }]}
            """.trimIndent(),
        )
        val activity = HubActivity(
            id = "902",
            name = "Watch Samsung",
            displayName = "Watch Samsung",
            type = 1,
            roles = listOf(HubRole(deviceId = "39000060", roleType = "DisplayActivityRole", powerOnOrder = 1)),
        )
        val snap = HubConfigSnapshot(
            revision = "rev-samsung-1",
            rawRoot = JsonObject(emptyMap()),
            activityList = JsonObject(emptyMap()),
            mapList = JsonObject(mapOf("ButtonMaps" to JsonArray(emptyList()))),
            functionList = JsonObject(emptyMap()),
            deviceList = deviceList,
            activities = listOf(activity),
            devices = listOf(samsung, webos),
        )

        assertEquals(DeviceTouchScreen.MANAGED, DeviceTouchScreens.state(snap, "39000060"))

        val entry = DeviceSettingsModel.deviceEntry(snap, "39000060")!!
        val settings = DeviceSettingsModel.read(entry)
        assertEquals(PowerType.DISCRETE, settings.powerType)
        assertEquals("Power On", settings.powerOn)
        assertEquals("Power Off", settings.powerOff)
        assertTrue(DeviceSettingsModel.validate(settings, samsung.commands.map { it.name }).isEmpty())
    }
}
