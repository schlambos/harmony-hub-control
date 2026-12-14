package app.melodious.protocol.model

import app.melodious.protocol.graph.ActivityGraphBuilder
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** Favorite channels and action tiles (#310): the same cases as the web's favorites-model.test.mjs. */
class FavoritesTest {
    private fun reply(text: String) = Favorites.fromReply(Json.parseToJsonElement(text).jsonObject)

    private val tiled = """
        {"ok":true,"exists":true,"canCreate":true,"actionTiles":true,"etag":"\"e2\"","max":64,"positions":[
          {"number":"2","name":"Kids","station":"s1","image":"aa-01.png","logo":"ci_aa-01","stored":true},
          {"number":"900","name":"Garage","station":"a1","action":{"deviceId":30,"command":"Input 2"}},
          {"number":"901","name":"Broken","station":"a2","action":{"deviceId":"30"}}
        ]}
    """.trimIndent()

    @Test
    fun `reads the hub's list, a tile's action, and a broken action as a plain channel`() {
        val r = reply(tiled)
        assertTrue(r.exists && r.canCreate && r.actionTiles)
        assertEquals("\"e2\"", r.etag)
        assertEquals(listOf("2", "900", "901"), r.positions.map { it.number })
        assertEquals("ci_aa-01", r.positions[0].logo)
        assertEquals("aa-01.png", r.positions[0].image)
        assertNull(r.positions[0].action)
        assertEquals(FavoriteAction("30", "Input 2"), r.positions[1].action)
        assertNull(r.positions[2].action)
        assertEquals(3, r.positions.map { it.key }.toSet().size)
    }

    @Test
    fun `an older hub's answer offers no tiles, and an answer without positions is empty`() {
        val old = reply("""{"ok":true,"exists":false,"canCreate":true,"count":0}""")
        assertFalse(old.actionTiles)
        assertTrue(old.positions.isEmpty())
        assertEquals(64, old.max)
        val cannot = reply("""{"ok":true,"exists":false,"canCreate":false,"reason":"this device was made on the hub"}""")
        assertFalse(cannot.canCreate)
        assertEquals("this device was made on the hub", cannot.reason)
    }

    @Test
    fun `a new tile gets the lowest number from 900 that no favorite uses`() {
        assertEquals("900", Favorites.nextActionNumber(emptyList()))
        val list = reply(tiled).positions
        assertEquals("902", Favorites.nextActionNumber(list))
        assertEquals("901", Favorites.nextActionNumber(listOf(Favorite("a", number = " 900 "), Favorite("b", number = "902"))))
        val tile = Favorites.newActionTile(list)
        assertEquals("902", tile.number)
        assertEquals(FavoriteAction("", ""), tile.action)
        assertEquals("", tile.station)
    }

    @Test
    fun `checks a favorite as the hub does`() {
        assertTrue(Favorites.errors(Favorite("k", number = "12", name = "News")).isEmpty())
        assertTrue(Favorites.errors(Favorite("k", number = " 12-1 ", name = " News ")).isEmpty())
        assertTrue("number" in Favorites.errors(Favorite("k", number = "", name = "News")))
        assertTrue("number" in Favorites.errors(Favorite("k", number = "12a", name = "News")))
        assertTrue("number" in Favorites.errors(Favorite("k", number = "123456789", name = "News")))
        assertTrue("name" in Favorites.errors(Favorite("k", number = "1", name = "  ")))
        assertTrue("name" in Favorites.errors(Favorite("k", number = "1", name = "č".repeat(33))))
        assertTrue("name" in Favorites.errors(Favorite("k", number = "1", name = "a\tb")))
    }

    @Test
    fun `a tile needs a device and a command, and a number of its own`() {
        val ok = Favorite("t", number = "900", name = "Garage", action = FavoriteAction("30", "Input 2"))
        assertTrue(Favorites.errors(ok).isEmpty())
        assertTrue("action" in Favorites.errors(ok.copy(action = FavoriteAction("", ""))))
        assertTrue("action" in Favorites.errors(ok.copy(action = FavoriteAction("30", ""))))
        assertTrue("action" in Favorites.errors(ok.copy(action = FavoriteAction("30", "x".repeat(65)))))
        assertTrue("name" in Favorites.errors(ok.copy(name = "")))
        assertTrue(Favorites.errors(ok, listOf(Favorite("c", number = "900", name = "TV 900")))["number"].orEmpty().contains("of its own"))
        assertTrue(Favorites.errors(Favorite("c", number = "900", name = "TV 900"), listOf(ok))["number"].orEmpty().contains("action tile uses this number"))
        assertTrue("two plain channels may share a number, as before",
            Favorites.errors(Favorite("a", number = "3", name = "News"), listOf(Favorite("b", number = "3", name = "News too"))).isEmpty())
    }

    @Test
    fun `the save sends a tile's action, null for a channel, and a new logo once by place`() {
        val (kids, garage) = reply(tiled).positions
        val body = Favorites.saveBody(
            "20", "\"e2\"",
            listOf(
                garage,
                kids.copy(name = " Kids "),
                Favorites.newActionTile(listOf(kids, garage)).copy(name = " Lamp ", action = FavoriteAction("31", "PowerOn"), upload = "data:image/png;base64,AAAA"),
            ),
        )
        assertEquals(
            Json.parseToJsonElement(
                """{"deviceId":"20","positions":[
                  {"number":"900","name":"Garage","station":"a1","action":{"deviceId":"30","command":"Input 2"}},
                  {"number":"2","name":"Kids","station":"s1","action":null,"image":"aa-01.png"},
                  {"number":"901","name":"Lamp","action":{"deviceId":"31","command":"PowerOn"},"logo":0}
                ],"etag":"\"e2\"","logos":["data:image/png;base64,AAAA"]}""",
            ),
            body,
        )
        val positions = body["positions"]!!.jsonArray.map { it.jsonObject }
        assertEquals("a channel says null, so a removed action goes", JsonNull, positions[1]["action"])
        val empty = Favorites.saveBody("20", "", emptyList())
        assertEquals(JsonObject(mapOf("deviceId" to kotlinx.serialization.json.JsonPrimitive("20"), "positions" to JsonArray(emptyList()))), empty)
    }

    @Test
    fun `knows when there is something to save, and moves an entry`() {
        val list = reply(tiled).positions
        val saved = Favorites.signature(list)
        assertEquals("keys don't count", saved, Favorites.signature(reply(tiled).positions))
        assertEquals("nor does padding", saved, Favorites.signature(list.map { it.copy(name = " ${it.name} ") }))
        assertFalse(saved == Favorites.signature(Favorites.move(list, 0, 1)))
        assertFalse(saved == Favorites.signature(listOf(list[0], list[1].copy(action = FavoriteAction("30", "PowerOn")), list[2])))
        assertFalse(saved == Favorites.signature(listOf(list[0], list[1].copy(action = null), list[2])))
        assertFalse(saved == Favorites.signature(listOf(list[0].copy(upload = "data:image/png;base64,AAAA"), list[1], list[2])))
        assertEquals(listOf("900", "2", "901"), Favorites.move(list, 0, 1).map { it.number })
        assertEquals(list, Favorites.move(list, 0, -1))
        assertEquals(list, Favorites.move(list, 2, 1))
    }

    @Test
    fun `finds the channel device, the activities that share it, and the tuning default`() {
        val snapshot = ActivityGraphBuilder.parseConfigSnapshot(
            Json.parseToJsonElement(
                """{"activityList":{"Activities":[
                  {"Id-":1,"Name":"TV","IsTuningDefault":true,"Roles":[{"Id-":1,"DeviceId-":10,"__type":"DisplayActivityRole"},{"Id-":2,"DeviceId-":20,"__type":"ChannelChangingActivityRole"}]},
                  {"Id-":2,"Name":"Film","Roles":[{"Id-":3,"DeviceId-":10,"__type":"DisplayActivityRole"}]},
                  {"Id-":3,"Name":"Guest TV","IsTuningDefault":false,"Roles":[{"Id-":4,"DeviceId-":20,"__type":"ChannelChangingActivityRole"}]},
                  {"Id-":4,"Name":"Roku","IsTuningDefault":true,"Roles":[{"Id-":5,"DeviceId-":30,"__type":"ControlsRokuActivityRole"}]}
                ]},"mapList":{"ButtonMaps":[]},"functionList":{"FunctionMaps":[]},"deviceList":{"DevicesWithFeatures":[]}}""",
            ).jsonObject,
        )
        val byId = snapshot.activities.associateBy { it.id }
        assertEquals("20", Favorites.channelDeviceId(byId["1"]))
        assertEquals("", Favorites.channelDeviceId(byId["2"]))
        assertEquals("", Favorites.channelDeviceId(null))
        assertEquals("30", Favorites.channelDeviceId(byId["4"]))
        assertEquals("ControlsRokuActivityRole", Favorites.favoritesRole(byId["4"])?.first)
        assertEquals(listOf("Guest TV"), Favorites.sharingActivities(snapshot.activities, "20", "1"))
        assertEquals(true, Favorites.isTuningDefault(snapshot, "1"))
        assertEquals(false, Favorites.isTuningDefault(snapshot, "3"))
        assertNull("the hub doesn't say", Favorites.isTuningDefault(snapshot, "2"))
    }

    @Test
    fun `the remote hint follows IsTuningDefault for every role, and there can be two defaults`() {
        // Stock (appscommon/favoritesmanager.lua updateInfoFromActivity): every activity with
        // IsTuningDefault and one of the four roles gets favorites, keyed by activity.
        val rokuEditing = " Their order, names and which ones are shown are saved on the hub." +
            " Apps and channels the device reports stay in its list, so a refresh brings back any you remove here."
        assertEquals(
            "The remote shows these favorites in this activity because it is the default activity for Roku." + rokuEditing,
            Favorites.remoteHint("Watch using Roku", "Roku", ipFavorites = true, tuningDefault = true),
        )
        assertEquals(
            "The remote won't show these favorites in \u201cRoku in the bedroom\u201d because it isn't the default activity for Roku." + rokuEditing,
            Favorites.remoteHint("Roku in the bedroom", "Roku", ipFavorites = true, tuningDefault = false),
        )
        assertEquals(
            "The remote won't show these favorites in \u201cGuest TV\u201d because it isn't the default activity for Cable box.",
            Favorites.remoteHint("Guest TV", "Cable box", ipFavorites = false, tuningDefault = false),
        )
        // Two defaults at once (a PVR and a Roku): each is shown favorites, neither is "the one only".
        val pvr = Favorites.remoteHint("Watch PVR", "Cable box", ipFavorites = false, tuningDefault = true)
        val roku = Favorites.remoteHint("Watch using Roku", "Roku", ipFavorites = true, tuningDefault = true)
        assertEquals("The remote shows these favorites in this activity because it is the default activity for Cable box.", pvr)
        assertTrue(roku.startsWith("The remote shows these favorites in this activity"))
        assertFalse(pvr.contains("one activity only"))
        assertFalse(roku.contains("one activity only"))
        assertEquals(
            "The remote shows favorites in an activity that is the default activity for its device.",
            Favorites.remoteHint("TV", "Cable box", ipFavorites = false, tuningDefault = null),
        )
    }

    @Test
    fun `fits a picture into the logo square without cropping, and says what a tile does`() {
        assertEquals(listOf(0, 33, 108, 43), Favorites.fitRect(200, 80).toList())
        assertEquals(listOf(33, 0, 43, 108), Favorites.fitRect(80, 200).toList())
        assertEquals(listOf(0, 0, 108, 108), Favorites.fitRect(0, 0).toList())
        assertEquals("Runs LG TV · Netflix", Favorites.tileSummary(FavoriteAction("7", "Netflix"), "LG TV"))
        assertEquals("Runs a device that's gone · Netflix", Favorites.tileSummary(FavoriteAction("7", "Netflix"), null))
        assertEquals("Action tile · nothing picked yet", Favorites.tileSummary(FavoriteAction("", ""), null))
    }

    @Test
    fun `wizard auto-sets IsTuningDefault only when the new activity is its favourite device's only activity`() {
        val base = ActivityGraphBuilder.parseConfigSnapshot(
            Json.parseToJsonElement(
                """{"activityList":{"Activities":[
                  {"Id-":1,"Name":"Roku","ActivityOrder":0,"IsTuningDefault":true,"Roles":[{"Id-":1,"DeviceId-":30,"__type":"ControlsRokuActivityRole","PowerOnOrder":0,"PowerOffOrder":0}]}
                ]},"mapList":{"ButtonMaps":[
                  {"__type":"ActivityButtonMap","ButtonMapId-":5001,"ActivityId-":1,"ButtonMapIdentifier":"16414Activity1","RemoteId-":8001,"SurfaceId-":7001,"ButtonMapSurfaceId-":7001,"Sequences":[],"Buttons":[]}
                ]},"functionList":{"FunctionMaps":[
                  {"__type":"ActivityFunctionMap","ActivityId-":1,"UIModeName":"Functions.UserConfigurator.1","FunctionGroups":[]}
                ]},"deviceList":{"DevicesWithFeatures":[
                  {"Device":{"Id-":20,"Name":"Cable","Transport":1},"Commands":[]},
                  {"Device":{"Id-":30,"Name":"Roku","Transport":4},"Commands":[]}
                ]}}""",
            ).jsonObject,
        )
        val first = ActivityGraphBuilder.buildActivityGraph(
            snapshot = base,
            draft = ActivityWizardDraft(
                name = "Watch Cable",
                type = 1,
                roles = listOf(WizardRoleDraft(deviceId = "20", roleType = "ChannelChangingActivityRole")),
                buttons = emptyMap(),
            ),
        )
        val firstAct = (first.activityList["Activities"] as JsonArray).map { it.jsonObject }
            .first { it["Id-"]?.jsonPrimitive?.content == first.activityId }
        assertEquals(JsonPrimitive(true), firstAct["IsTuningDefault"])

        val afterFirst = base.copy(activityList = first.activityList, mapList = first.mapList, functionList = first.functionList)
        val second = ActivityGraphBuilder.buildActivityGraph(
            snapshot = afterFirst,
            draft = ActivityWizardDraft(
                name = "Bedroom Cable",
                type = 1,
                roles = listOf(WizardRoleDraft(deviceId = "20", roleType = "ChannelChangingActivityRole")),
                buttons = emptyMap(),
            ),
        )
        val secondAct = (second.activityList["Activities"] as JsonArray).map { it.jsonObject }
            .first { it["Id-"]?.jsonPrimitive?.content == second.activityId }
        assertFalse(secondAct["IsTuningDefault"] == JsonPrimitive(true))
    }
}
