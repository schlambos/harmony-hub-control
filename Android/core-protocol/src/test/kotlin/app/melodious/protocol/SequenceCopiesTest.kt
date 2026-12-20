package app.melodious.protocol

import app.melodious.protocol.graph.ActivityGraphBuilder
import app.melodious.protocol.graph.SequenceStep
import app.melodious.protocol.graph.TouchScreenGraph
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The engine looks a sequence up in the pressed button's own map only, so each remote's map
 * holds its own copy. Editing or deleting a sequence in the app must reach every copy, or a
 * Smart Control key keeps running the old steps (#369).
 */
class SequenceCopiesTest {
    private val step = """{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"PowerOn","FunctionId-":1,"Order":0,"EventType":0,"Id":0,"Duration":null}"""
    private fun sequence(id: Int, name: String = "TurnOnAmp") = """{"SequenceId":$id,"Name":"$name","Actions":[$step]}"""
    private fun runs(id: Int, eventType: Int) = """{"__type":"ButtonSequenceAction","SequenceId":$id,"Order":0,"EventType":$eventType,"Id":0}"""
    private val volumeUp = """{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"VolumeUp","FunctionId-":2,"Order":0,"EventType":1,"Id":0}"""

    /** 501 on the Touch; the Smart Control has it under the same id, the Companion under 777 (a web copy). */
    private fun config(other: String = sequence(600, "Other")) = """
        {"revision":"r","activityList":{"Activities":[{"Id-":5,"Name":"Watch TV","Roles":[]}]},"functionList":{"FunctionMaps":[]},
         "deviceList":{"DevicesWithFeatures":[{"Device":{"Id-":9,"Name":"Amp"},"Commands":[{"Name":"PowerOn","FunctionId-":1},{"Name":"VolumeUp","FunctionId-":2}]}]},
         "mapList":{"ButtonMaps":[
           {"ButtonMapId-":2,"ActivityId-":5,"ButtonMapIdentifier":"16417Activity5","SurfaceId-":21,"ButtonMapSurfaceId-":22,"RemoteId-":23,"__type":"ActivityButtonMap","Sequences":[${sequence(501)}],"Buttons":[]},
           {"ButtonMapId-":1,"ActivityId-":5,"ButtonMapIdentifier":"16414Activity5","__type":"ActivityButtonMap","DateModified":null,"Sequences":[${sequence(501)},$other],"Buttons":[
             {"__type":"HardRemoteButton","ButtonId":100,"ButtonKey":"Green","ButtonState":1,"ButtonAction":${runs(501, 1)},"ButtonLongPressAction":null,"ButtonDoublePressAction":null},
             {"__type":"HardRemoteButton","ButtonId":101,"ButtonKey":"Red","ButtonState":1,"ButtonAction":$volumeUp,"ButtonLongPressAction":${runs(501, 2)},"ButtonDoublePressAction":null}
           ]},
           {"ButtonMapId-":3,"ActivityId-":5,"ButtonMapIdentifier":"16422Activity5","__type":"ActivityButtonMap","Sequences":[${sequence(777)}],"Buttons":[
             {"__type":"HardRemoteButton","ButtonId":200,"ButtonKey":"Green","ButtonState":1,"ButtonAction":${runs(777, 1)},"ButtonLongPressAction":null,"ButtonDoublePressAction":null}
           ]},
           {"ButtonMapId-":4,"ActivityId-":6,"ButtonMapIdentifier":"16414Activity6","__type":"ActivityButtonMap","Sequences":[${sequence(501)}],"Buttons":[]}
         ]}}
    """.trimIndent()

    private fun snapshot(text: String = config()) = ActivityGraphBuilder.parseConfigSnapshot(Json.parseToJsonElement(text).jsonObject)
    private fun JsonObject.text(key: String) = (this[key] as? JsonPrimitive)?.contentOrNull
    private fun map(mapList: JsonObject, identifier: String) =
        mapList["ButtonMaps"]!!.jsonArray.map { it.jsonObject }.first { it.text("ButtonMapIdentifier") == identifier }
    private fun sequences(map: JsonObject) = (map["Sequences"] as JsonArray).map { it.jsonObject }
    private fun keys(map: JsonObject) = (map["Buttons"] as JsonArray).map { it.jsonObject.text("ButtonKey") }

    @Test
    fun `an edited sequence replaces every remote's copy, and each copy keeps its own id`() {
        val snap = snapshot()
        val draft = TouchScreenGraph.read(snap, "5")
        assertEquals("the copy under another id is the same sequence, and Other is separate", listOf(501, 600),
            draft.sequences.mapNotNull { it.sequenceId })
        val edited = draft.copy(
            sequences = draft.sequences.map {
                if (it.sequenceId == 501) it.copy(name = "Amp on", steps = it.steps + SequenceStep.Delay(2.0) + SequenceStep.Command("9", "VolumeUp", 2, holdMs = 1500))
                else it
            },
        )
        val built = TouchScreenGraph.build(snap, edited).mapList
        for ((identifier, id) in listOf("16417Activity5" to 501, "16414Activity5" to 501, "16422Activity5" to 777)) {
            val copy = sequences(map(built, identifier)).first { (it["SequenceId"] as JsonPrimitive).intOrNull == id }
            assertEquals(identifier, "Amp on", copy.text("Name"))
            val actions = (copy["Actions"] as JsonArray).map { it.jsonObject }
            assertEquals(identifier, listOf("PowerOn", null, "VolumeUp"), actions.map { it.text("CommandName") })
            assertEquals(identifier, "1500", actions[2].text("Duration"))
            assertEquals(identifier, JsonNull, actions[0]["Duration"])
        }
        // The key still runs its own map's copy, and nothing else in that map moved.
        val smart = map(built, "16414Activity5")
        assertEquals(listOf("Green", "Red"), keys(smart))
        assertEquals(sequence(600, "Other"), sequences(smart).first { it.text("Name") == "Other" }.toString())
        assertTrue(smart.text("DateModified").orEmpty().startsWith("/Date("))
        // Another activity's sequence with the same id is not this activity's.
        assertEquals(map(snap.mapList, "16414Activity6"), map(built, "16414Activity6"))
    }

    @Test
    fun `a save that changes no sequence leaves the other remotes' maps exactly as they are`() {
        val snap = snapshot()
        val built = TouchScreenGraph.build(snap, TouchScreenGraph.read(snap, "5")).mapList
        for (identifier in listOf("16414Activity5", "16422Activity5", "16414Activity6")) {
            assertEquals(identifier, map(snap.mapList, identifier), map(built, identifier))
        }
    }

    @Test
    fun `a deleted sequence leaves every map, with the keys that ran it, and a hold that ran it is cleared`() {
        val snap = snapshot()
        val draft = TouchScreenGraph.read(snap, "5")
        val built = TouchScreenGraph.build(snap, draft.copy(sequences = draft.sequences.filter { it.name == "Other" })).mapList
        assertEquals(listOf("Other"), sequences(map(built, "16417Activity5")).map { it.text("Name") })
        val smart = map(built, "16414Activity5")
        assertEquals(listOf("Other"), sequences(smart).map { it.text("Name") })
        assertEquals("the key whose press ran it is gone", listOf("Red"), keys(smart))
        val red = (smart["Buttons"] as JsonArray).first().jsonObject
        assertEquals(JsonNull, red["ButtonLongPressAction"])
        assertEquals("VolumeUp", (red["ButtonAction"] as JsonObject).text("CommandName"))
        val companion = map(built, "16422Activity5")
        assertTrue(sequences(companion).isEmpty())
        assertFalse(keys(companion).contains("Green"))
        assertEquals(map(snap.mapList, "16414Activity6"), map(built, "16414Activity6"))
    }
}
