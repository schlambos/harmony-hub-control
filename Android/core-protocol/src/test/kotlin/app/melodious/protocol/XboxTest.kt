package app.melodious.protocol

import app.melodious.protocol.model.DeviceCommand
import app.melodious.protocol.model.DeviceSettingsModel
import app.melodious.protocol.model.HubDevice
import app.melodious.protocol.model.PowerType
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class XboxTest {

    private val xbox = HubDevice(
        id = "39000030",
        name = "Cinema Xbox",
        manufacturer = "Microsoft",
        model = "Xbox",
        type = "GameConsole",
        transport = 64,
        commands = listOf(DeviceCommand(name = "PowerOn")),
        autoDetectedId = "melodious-xbox-39000030",
    )

    @Test
    fun `network Xbox is distinct from Home Assistant and other network devices`() {
        assertTrue(xbox.isXboxConsole)
        assertFalse(xbox.isHomeAssistant)
        assertFalse(xbox.isNetwork)
        assertFalse(xbox.isNetworkTv)
        assertFalse(xbox.isWebOsTv)
        assertFalse(xbox.isSwitch2Wake)
        assertFalse(xbox.isBluetoothHid)
    }

    @Test
    fun `wake-only power settings validate without an Off command`() {
        // The hub writes discrete power with only an On action (there is no
        // network Power Off for an Xbox), so the settings validate as wake-only.
        val deviceList = Json.decodeFromString<JsonObject>(
            """
            {"DevicesWithFeatures":[{
              "Device":{
                "Id-":39000030,
                "Name":"Cinema Xbox",
                "Transport":64,
                "AutoDetectedDevice":{"Id":"melodious-xbox-39000030"}
              },
              "Commands":[{"Name":"PowerOn"}],
              "DeviceFeatures":[{
                "__type":"PowerFeature",
                "PowerTypeId":1,
                "PowerOnActions":[{"__type":"IRPressAction","IRCommandName":"PowerOn"}],
                "PowerOffActions":[]
              }]
            }]}
            """.trimIndent(),
        )
        val entry = DeviceSettingsModel.deviceEntry(
            app.melodious.protocol.model.HubConfigSnapshot(
                revision = "rev-1",
                rawRoot = JsonObject(emptyMap()),
                activityList = JsonObject(emptyMap()),
                mapList = JsonObject(emptyMap()),
                functionList = JsonObject(emptyMap()),
                deviceList = deviceList,
                activities = emptyList(),
                devices = listOf(xbox),
            ),
            "39000030",
        )!!
        val settings = DeviceSettingsModel.read(entry)
        assertEquals(PowerType.DISCRETE, settings.powerType)
        assertEquals("PowerOn", settings.powerOn)
        assertEquals("", settings.powerOff)
        assertTrue(
            DeviceSettingsModel.validate(settings, listOf("PowerOn"), wakeOnly = xbox.isXboxConsole).isEmpty(),
        )
        assertTrue(DeviceSettingsModel.validate(settings, listOf("PowerOn")).isNotEmpty())
    }
}
