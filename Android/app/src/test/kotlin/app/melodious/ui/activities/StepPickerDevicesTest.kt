package app.melodious.ui.activities

import app.melodious.protocol.graph.ActivityGraphBuilder
import app.melodious.protocol.graph.SequenceStep
import app.melodious.protocol.model.DeviceCommand
import app.melodious.protocol.model.HubDevice
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import org.junit.Assert.assertEquals
import org.junit.Test

/** Discussion #584: a start or end step can use any device on the hub, not only the activity's own. */
class StepPickerDevicesTest {

    private val tv = HubDevice(id = "10", name = "LG TV", commands = listOf(DeviceCommand("Home", 1)))
    private val amp = HubDevice(id = "11", name = "Amp", commands = listOf(DeviceCommand("Mute", 2)))
    private val lamp = HubDevice(
        id = "20",
        name = "Lamp",
        transport = 64,
        commands = listOf(DeviceCommand("PowerOn", 3), DeviceCommand("Toggle", 4)),
    )
    private val blind = HubDevice(id = "21", name = "blind", commands = listOf(DeviceCommand("Open", 5)))
    private val hub = listOf(lamp, tv, blind, amp)

    @Test
    fun `lists every device, the activity's own first in their order, then the rest by name`() {
        val devices = stepPickerDevices(hub, activityDeviceIds = listOf("10", "11", "10"))
        assertEquals(listOf("LG TV", "Amp", "blind", "Lamp"), devices.map { it.name })
    }

    @Test
    fun `a device outside the activity can be picked, power commands left out as for the others`() {
        val devices = stepPickerDevices(hub, activityDeviceIds = listOf("10"))
        val matches = filterPickerCommands(devices, "20", "") { it.startsWith("Power") }
        assertEquals(listOf("20:Toggle"), matches.map { "${it.device.id}:${it.label}" })
    }

    @Test
    fun `a saved step for it shows the device's name and is written back as it was`() {
        val step = SequenceStep.Command("20", "Toggle", 4)
        // The list the editor draws its rows from now holds every device.
        assertEquals("Lamp · Toggle", describe(step, stepPickerDevices(hub, activityDeviceIds = listOf("10"))))

        val json = ActivityGraphBuilder.activityActionsJson(listOf(step))
        val action = json.jsonArray.single().jsonObject
        assertEquals("20", action["DeviceId-"]!!.jsonPrimitive.content)
        assertEquals("Toggle", action["CommandName"]!!.jsonPrimitive.content)
        val back = ActivityGraphBuilder.parseActivityActions(json)!!.single() as SequenceStep.Command
        assertEquals("20" to "Toggle", back.deviceId to back.command)
    }
}
