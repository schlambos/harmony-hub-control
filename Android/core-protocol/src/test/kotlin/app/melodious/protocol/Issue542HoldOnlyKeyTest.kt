package app.melodious.protocol

import app.melodious.protocol.graph.ActivityGraphBuilder
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * #542: in the remote view a key with any action is lit. A sequence press was
 * already resolved (#369); a key that only has a long press (here: a sequence)
 * was skipped entirely because its press action is missing.
 */
class Issue542HoldOnlyKeyTest {
    private val config = """
        {"revision":"r","activityList":{"Activities":[{"Id-":5,"Name":"Watch TV","Roles":[]}]},"functionList":{"FunctionMaps":[]},
         "deviceList":{"DevicesWithFeatures":[{"Device":{"Id-":9,"Name":"Amp"},"Commands":[{"Name":"PowerOn","FunctionId-":1},{"Name":"Exit","FunctionId-":2},{"Name":"InputHdmi2","FunctionId-":3}]}]},
         "mapList":{"ButtonMaps":[
           {"ButtonMapId-":1,"ActivityId-":5,"ButtonMapIdentifier":"16414Activity5","SurfaceId-":11,"ButtonMapSurfaceId-":12,"RemoteId-":13,"__type":"ActivityButtonMap","Sequences":[
             {"SequenceId":1726010,"Name":"Fix PC","Actions":[{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"Exit","FunctionId-":2,"Order":2,"EventType":0,"Id":7366340},{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"InputHdmi2","FunctionId-":3,"Order":3,"EventType":0,"Id":7366341}]}
           ],"Buttons":[
             {"__type":"HardRemoteButton","FunctionGroupType":0,"ButtonId":100,"ButtonKey":"Green","ButtonState":1,"ButtonAction":{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"Exit","FunctionId-":2,"Order":0,"EventType":1,"Id":0},"ButtonLongPressAction":{"__type":"ButtonSequenceAction","Order":0,"Id":0,"EventType":2,"SequenceId":1726010},"ButtonDoublePressAction":null},
             {"__type":"HardRemoteButton","FunctionGroupType":0,"ButtonId":101,"ButtonKey":"Red","ButtonState":1,"ButtonAction":{"__type":"ButtonSequenceAction","Order":0,"Id":0,"EventType":1,"SequenceId":1726010},"ButtonLongPressAction":null,"ButtonDoublePressAction":null},
             {"__type":"HardRemoteButton","FunctionGroupType":0,"ButtonId":102,"ButtonKey":"Yellow","ButtonState":1,"ButtonAction":null,"ButtonLongPressAction":{"__type":"ButtonSequenceAction","Order":0,"Id":0,"EventType":2,"SequenceId":1726010},"ButtonDoublePressAction":null},
             {"__type":"HardRemoteButton","FunctionGroupType":0,"ButtonId":103,"ButtonKey":"Guide","ButtonState":1,"ButtonAction":null,"ButtonLongPressAction":null,"ButtonDoublePressAction":null}
           ]}
         ]}}
    """.trimIndent()

    private fun snapshot() = ActivityGraphBuilder.parseConfigSnapshot(Json.parseToJsonElement(config).jsonObject)

    @Test
    fun `remote key map includes sequence presses and hold-only keys, not empty keys`() {
        val keys = ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot(), "5")

        val red = keys.getValue("Red")
        assertEquals(1726010, red.pressSequenceId)
        assertEquals("Fix PC", red.pressSequenceName)

        val yellow = keys.getValue("Yellow")
        assertEquals(null, yellow.pressSequenceId)
        assertEquals("", yellow.pressCommand)
        assertEquals(1726010, yellow.holdSequenceId)
        assertEquals("Fix PC", yellow.holdSequenceName)
        assertTrue(yellow.hasHold)
        assertTrue(yellow.summaryText.contains("No press"))
        assertTrue(yellow.summaryText.contains("Fix PC"))

        val green = keys.getValue("Green")
        assertEquals("Exit", green.pressCommand)
        assertEquals(1726010, green.holdSequenceId)

        assertFalse("Guide has nothing assigned", keys.containsKey("Guide"))
    }
}
