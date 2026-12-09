package app.melodious.protocol

import app.melodious.protocol.graph.ActivityGraphBuilder
import app.melodious.protocol.graph.SequenceDraft
import app.melodious.protocol.graph.SequenceStep
import app.melodious.protocol.graph.TouchScreenGraph
import app.melodious.protocol.model.ActivityWizardDraft
import app.melodious.protocol.model.ButtonMappingSource
import app.melodious.protocol.model.WizardButtonMapping
import app.melodious.protocol.model.WizardRoleDraft
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.contentOrNull
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** #369: a sequence as a hard key's press (and hold) on a remote without a screen. */
class Issue369SequencePressTest {
    private val config = """
        {"revision":"r","activityList":{"Activities":[{"Id-":5,"Name":"Watch TV","Roles":[{"Id-":1,"DeviceId-":9,"__type":"VolumeActivityRole"}]}]},"functionList":{"FunctionMaps":[{"__type":"ActivityFunctionMap","ActivityId-":5,"FunctionGroups":[]}]},
         "deviceList":{"DevicesWithFeatures":[{"Device":{"Id-":9,"Name":"Amp"},"Commands":[{"Name":"PowerOn","FunctionId-":1},{"Name":"VolumeUp","FunctionId-":2}]}]},
         "mapList":{"ButtonMaps":[
           {"ButtonMapId-":1,"ActivityId-":5,"ButtonMapIdentifier":"16414Activity5","SurfaceId-":11,"ButtonMapSurfaceId-":12,"RemoteId-":13,"__type":"ActivityButtonMap","Sequences":[],"Buttons":[
             {"__type":"HardRemoteButton","FunctionGroupType":0,"ButtonId":100,"ButtonKey":"Green","ButtonState":1,"ButtonAction":{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"VolumeUp","FunctionId-":2,"Order":0,"EventType":1,"Id":0},"ButtonLongPressAction":null,"ButtonDoublePressAction":null},
             {"__type":"HardRemoteButton","FunctionGroupType":0,"ButtonId":101,"ButtonKey":"Red","ButtonState":1,"ButtonAction":{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"VolumeUp","FunctionId-":2,"Order":0,"EventType":1,"Id":0},"ButtonLongPressAction":null,"ButtonDoublePressAction":null}
           ]},
           {"ButtonMapId-":2,"ActivityId-":5,"ButtonMapIdentifier":"16417Activity5","SurfaceId-":21,"ButtonMapSurfaceId-":22,"RemoteId-":23,"__type":"ActivityButtonMap","Sequences":[
             {"SequenceId":501,"Name":"TurnOnAmp","Actions":[{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"PowerOn","FunctionId-":1,"Order":0}]}
           ],"Buttons":[]}
         ]}}
    """.trimIndent()

    private fun snapshot() = ActivityGraphBuilder.parseConfigSnapshot(Json.parseToJsonElement(config).jsonObject)

    private fun mapsOf(mapList: JsonObject) = mapList["ButtonMaps"]!!.jsonArray.map { it.jsonObject }
    private fun JsonObject.text(key: String) = (this[key] as? kotlinx.serialization.json.JsonPrimitive)?.contentOrNull
    private fun hard(map: JsonObject, key: String) =
        (map["Buttons"] as JsonArray).map { it.jsonObject }.first { it.text("ButtonKey") == key }
    private fun sequences(map: JsonObject) = (map["Sequences"] as? JsonArray).orEmpty().map { it.jsonObject }

    @Test
    fun `wizard writes a sequence press and hold on Smart Control keys, carried into each map`() {
        val draft = ActivityWizardDraft(
            editActivityId = "5",
            name = "Watch TV",
            roles = listOf(WizardRoleDraft("VolumeActivityRole", "9")),
            buttons = mapOf(
                "Green" to WizardButtonMapping(
                    deviceId = "", commandName = "",
                    pressSequenceId = 501, pressSequenceName = "TurnOnAmp",
                    source = ButtonMappingSource.USER,
                ),
                "Red" to WizardButtonMapping(
                    deviceId = "9", commandName = "VolumeUp", functionId = 2,
                    holdSequenceId = 501, holdSequenceName = "TurnOnAmp",
                    source = ButtonMappingSource.USER,
                ),
            ),
        )
        val built = ActivityGraphBuilder.buildActivityGraph(snapshot(), draft)
        val smart = mapsOf(built.mapList).first { it.text("ButtonMapIdentifier") == "16414Activity5" }
        val green = hard(smart, "Green")["ButtonAction"] as JsonObject
        assertEquals("ButtonSequenceAction", green.text("__type"))
        assertEquals("1", green["EventType"]!!.jsonPrimitive.content)
        assertTrue("sequence copied into the Smart Control map", sequences(smart).any {
            it["SequenceId"]!!.jsonPrimitive.content == green["SequenceId"]!!.jsonPrimitive.content && it.text("Name") == "TurnOnAmp"
        })
        val red = hard(smart, "Red")["ButtonLongPressAction"] as JsonObject
        assertEquals("ButtonSequenceAction", red.text("__type"))
        assertEquals("2", red["EventType"]!!.jsonPrimitive.content)

        // The Touch mirror resolves its own copy in its map.
        val touch = mapsOf(built.mapList).first { it.text("ButtonMapIdentifier") == "16417Activity5" }
        val tGreen = hard(touch, "Green")["ButtonAction"] as JsonObject
        assertEquals("ButtonSequenceAction", tGreen.text("__type"))
        assertTrue(sequences(touch).any { it["SequenceId"]!!.jsonPrimitive.content == tGreen["SequenceId"]!!.jsonPrimitive.content })

        // Reading the built graph back keeps the sequence press and hold.
        val rebuilt = ActivityGraphBuilder.parseConfigSnapshot(
            kotlinx.serialization.json.JsonObject(
                snapshot().rawRoot + mapOf(
                    "activityList" to built.activityList,
                    "mapList" to built.mapList,
                    "functionList" to built.functionList,
                )
            )
        )
        val resolved = ActivityGraphBuilder.resolveActivityButtons(rebuilt, "5")
        assertEquals(501, resolved.getValue("Green").pressSequenceId)
        assertEquals("TurnOnAmp", resolved.getValue("Green").pressSequenceName)
        assertEquals(501, resolved.getValue("Red").holdSequenceId)
    }

    @Test
    fun `sequences can be created and read on a hub with no screen remote`() {
        // No 16417 map at all: the sequence lives in the Smart Control map.
        val smartOnly = """
            {"revision":"r","activityList":{"Activities":[{"Id-":5,"Name":"Watch TV","Roles":[]}]},"functionList":{"FunctionMaps":[]},
             "deviceList":{"DevicesWithFeatures":[{"Device":{"Id-":9,"Name":"Amp"},"Commands":[{"Name":"PowerOn","FunctionId-":1}]}]},
             "mapList":{"ButtonMaps":[
               {"ButtonMapId-":1,"ActivityId-":5,"ButtonMapIdentifier":"16414Activity5","SurfaceId-":11,"ButtonMapSurfaceId-":12,"RemoteId-":13,"__type":"ActivityButtonMap","Sequences":[
                 {"SequenceId":501,"Name":"TurnOnAmp","Actions":[{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"PowerOn","FunctionId-":1,"Order":0}]}
               ],"Buttons":[
                 {"__type":"HardRemoteButton","FunctionGroupType":0,"ButtonId":100,"ButtonKey":"Green","ButtonState":1,"ButtonAction":{"__type":"ButtonSequenceAction","SequenceId":501,"Order":0,"EventType":1,"Id":0},"ButtonLongPressAction":null,"ButtonDoublePressAction":null}
               ]}
             ]}}
        """.trimIndent()
        val snap = ActivityGraphBuilder.parseConfigSnapshot(Json.parseToJsonElement(smartOnly).jsonObject)
        val read = TouchScreenGraph.read(snap, "5")
        assertEquals(listOf("TurnOnAmp"), read.sequences.map { it.name })

        val draft = read.copy(
            sequences = read.sequences + SequenceDraft(
                key = "new-1", name = "Movie night",
                steps = listOf(SequenceStep.Command("9", "PowerOn", 1)),
            )
        )
        val built = TouchScreenGraph.build(snap, draft)
        val maps = mapsOf(built.mapList)
        assertTrue("no screen map is invented", maps.none { it.text("ButtonMapIdentifier")?.startsWith("16417") == true })
        val smart = maps.first { it.text("ButtonMapIdentifier") == "16414Activity5" }
        assertTrue(sequences(smart).map { it.text("Name") }.contains("Movie night"))
        assertEquals("Green", hard(smart, "Green").text("ButtonKey"))
    }
}
