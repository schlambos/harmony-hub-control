package app.melodious.protocol

import app.melodious.protocol.graph.ActivityGraphBuilder
import app.melodious.protocol.graph.SequenceStep
import app.melodious.protocol.graph.TouchScreenGraph
import app.melodious.protocol.model.DeviceCommand
import app.melodious.protocol.model.HubDevice
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** Held activity start/end and sequence steps (#248): Duration in ms on the command step. */
class HeldStepsTest {

    @Test
    fun `activity actions write Duration in ms, null when off, and read back unchanged`() {
        val steps = listOf(
            SequenceStep.Command("9", "1", holdMs = 1500),
            SequenceStep.Delay(1.0),
            SequenceStep.Command("9", "2"),
        )
        val json = ActivityGraphBuilder.activityActionsJson(steps)
        val items = json.map { it.jsonObject }
        assertEquals("1500", items[0]["Duration"]!!.jsonPrimitive.content)
        assertEquals("1", items[0]["CommandName"]!!.jsonPrimitive.content)
        // The delay keeps its own seconds Duration; an unheld command step is null.
        assertEquals("1.0", items[1]["Duration"]!!.jsonPrimitive.content)
        assertTrue(items[2]["Duration"] is JsonNull)
        assertEquals(steps, ActivityGraphBuilder.parseActivityActions(json))
    }

    @Test
    fun `existing off-grid Duration loads and saves unchanged`() {
        val raw = Json.parseToJsonElement(
            """[{"__type":"CommandActivityAction","ActionOrder":0,"DeviceId-":9,"CommandName":"1","Duration":1700},
                {"__type":"CommandActivityAction","ActionOrder":1,"DeviceId-":9,"CommandName":"2","Duration":null},
                {"__type":"CommandActivityAction","ActionOrder":2,"DeviceId-":9,"CommandName":"3"}]"""
        )
        val parsed = ActivityGraphBuilder.parseActivityActions(raw)
        assertEquals(
            listOf(
                SequenceStep.Command("9", "1", holdMs = 1700),
                SequenceStep.Command("9", "2"),
                SequenceStep.Command("9", "3"),
            ),
            parsed,
        )
        val rewritten = ActivityGraphBuilder.activityActionsJson(parsed!!)
        assertEquals("1700", rewritten[0].jsonObject["Duration"]!!.jsonPrimitive.content)
    }

    @Test
    fun `a non-numeric Duration keeps the whole list uneditable instead of dropping it`() {
        val raw = Json.parseToJsonElement(
            """[{"__type":"CommandActivityAction","ActionOrder":0,"DeviceId-":9,"CommandName":"1","Duration":"long"}]"""
        )
        assertNull(ActivityGraphBuilder.parseActivityActions(raw))
    }

    @Test
    fun `sequence steps round-trip a hold through TouchScreenGraph`() {
        val actions = Json.parseToJsonElement(
            """[{"__type":"ButtonCommandAction","Order":0,"DeviceId-":9,"CommandName":"1","FunctionId-":7,"Duration":1500},
                {"__type":"ButtonDelayAction","Order":1,"Duration":1.5},
                {"__type":"ButtonCommandAction","Order":2,"DeviceId-":9,"CommandName":"2","Duration":null}]"""
        )
        val steps = TouchScreenGraph.parseSteps(actions)
        assertEquals(
            listOf(
                SequenceStep.Command("9", "1", functionId = 7, holdMs = 1500),
                SequenceStep.Delay(1.5),
                SequenceStep.Command("9", "2"),
            ),
            steps,
        )
    }

    @Test
    fun `network commands cannot be held, IR and Bluetooth can`() {
        val ir = HubDevice(id = "1", name = "LG TV", transport = 1, commands = listOf(DeviceCommand("1", transportType = 1)))
        val ip = HubDevice(id = "2", name = "webOS TV", transport = 64, commands = listOf(DeviceCommand("1", transportType = 64)))
        val bt = HubDevice(id = "3", name = "Shield", transport = 32, commands = listOf(DeviceCommand("1", transportType = 32)))
        // Sony-style 65: IP device whose IR commands still hold; its IP commands do not.
        val sony = HubDevice(
            id = "4", name = "Sony", transport = 65,
            commands = listOf(
                DeviceCommand("1", transportType = 1),
                DeviceCommand("Netflix", transportType = 64),
            ),
        )
        assertTrue(ActivityGraphBuilder.holdSupported(ir, "1"))
        assertFalse(ActivityGraphBuilder.holdSupported(ip, "1"))
        assertTrue(ActivityGraphBuilder.holdSupported(bt, "1"))
        assertTrue(ActivityGraphBuilder.holdSupported(sony, "1"))
        assertFalse(ActivityGraphBuilder.holdSupported(sony, "Netflix"))
        // Unknown command falls back to the device transport: IP-only cannot hold.
        assertFalse(ActivityGraphBuilder.holdSupported(ip, "Missing"))
        assertTrue(ActivityGraphBuilder.holdSupported(ir, "Missing"))
        assertFalse(ActivityGraphBuilder.holdSupported(null, "1"))
    }

    @Test
    fun `stepper walks off, half-second steps, and the five-second cap`() {
        assertEquals(500, ActivityGraphBuilder.steppedHold(null, 1))
        assertNull(ActivityGraphBuilder.steppedHold(null, -1))
        assertNull(ActivityGraphBuilder.steppedHold(500, -1))
        assertEquals(1500, ActivityGraphBuilder.steppedHold(1000, 1))
        assertEquals(5000, ActivityGraphBuilder.steppedHold(5000, 1))
        // An off-grid value from an older config snaps to the grid when stepped.
        assertEquals(2000, ActivityGraphBuilder.steppedHold(1700, 1))
        assertEquals(1500, ActivityGraphBuilder.steppedHold(1700, -1))
    }
}
