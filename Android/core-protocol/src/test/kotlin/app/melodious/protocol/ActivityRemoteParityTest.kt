package app.melodious.protocol

import app.melodious.protocol.graph.ActivityGraphBuilder
import app.melodious.protocol.model.RemoteKeyLayout
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * #277: the web activity remote resolves its keys from every activity button map
 * (own 16414 first, then other remotes) and fills missing digits from the Touch's
 * on-screen number pad. Android used only one map, so colour keys and numbers
 * stored on another remote's activity map were missing.
 */
class ActivityRemoteParityTest {
    private fun snapshot(activityId: String = "5") = ActivityGraphBuilder.parseConfigSnapshot(fixture(activityId))

    private fun fixture(activityId: String): JsonObject = Json.parseToJsonElement(
        """
        {
          "revision": "r",
          "activityList": {"Activities": [
            {"Id-": 5, "Name": "Watch TV", "Roles": []},
            {"Id-": 6, "Name": "Listen", "Roles": []}
          ]},
          "functionList": {},
          "deviceList": {"DevicesWithFeatures": [
            {"Device": {"Id-": 9, "Name": "TV"},
             "Commands": [
               {"Name": "VolumeUp"}, {"Name": "Menu"}, {"Name": "Red"},
               {"Name": "Green"}, {"Name": "Yellow"}, {"Name": "Blue"},
               {"Name": "0"}, {"Name": "1"}, {"Name": "2"}, {"Name": "Dash"}, {"Name": "Enter"}
             ]},
            {"Device": {"Id-": 10, "Name": "Amp"},
             "Commands": [{"Name": "VolumeUp"}, {"Name": "VolumeDown"}]}
          ]},
          "mapList": {"ButtonMaps": [
            {"ActivityId-": 5, "ButtonMapIdentifier": "16414Activity5", "__type": "ActivityButtonMap", "Buttons": [
              {"__type": "HardRemoteButton", "ButtonKey": "VolumeUp",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "VolumeUp", "FunctionId-": 1}},
              {"__type": "HardRemoteButton", "ButtonKey": "Red",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "Red", "FunctionId-": 2}}
            ]},
            {"ActivityId-": 5, "ButtonMapIdentifier": "16417Activity5", "__type": "ActivityButtonMap", "Buttons": [
              {"__type": "HardRemoteButton", "ButtonKey": "Red",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 10, "CommandName": "VolumeUp"}},
              {"__type": "HardRemoteButton", "ButtonKey": "Green",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "Green", "FunctionId-": 3}},
              {"__type": "HardRemoteButton", "ButtonKey": "Yellow",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "Yellow", "FunctionId-": 4}},
              {"__type": "HardRemoteButton", "ButtonKey": "Blue",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "Blue", "FunctionId-": 5}},
              {"__type": "HardRemoteButton", "ButtonKey": "Menu",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "Menu", "FunctionId-": 6},
               "ButtonLongPressAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "Home", "FunctionId-": 7}},
              {"__type": "SoftRemoteButton", "FunctionGroupType": 2, "TextOnRemote": "1",
               "MenuItem": {"IndexInMenu": 0},
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "1", "FunctionId-": 8}},
              {"__type": "SoftRemoteButton", "FunctionGroupType": 2, "TextOnRemote": "0",
               "MenuItem": {"IndexInMenu": 10},
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "0", "FunctionId-": 9}},
              {"__type": "SoftRemoteButton", "FunctionGroupType": 0, "TextOnRemote": "Quick 1",
               "MenuItem": {"IndexInMenu": 2},
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "1", "FunctionId-": 8}}
            ]},
            {"ActivityId-": 5, "ButtonMapIdentifier": "16422Activity5", "__type": "ActivityButtonMap", "Buttons": [
              {"__type": "HardRemoteButton", "ButtonKey": "Number2",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 9, "CommandName": "2", "FunctionId-": 10}}
            ]},
            {"ActivityId-": 6, "ButtonMapIdentifier": "16414Activity6", "__type": "ActivityButtonMap", "Buttons": [
              {"__type": "HardRemoteButton", "ButtonKey": "VolumeUp",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 10, "CommandName": "VolumeUp"}}
            ]}
          ]}
        }
        """.trimIndent(),
    ).jsonObject

    @Test
    fun `activity remote keys use every activity map with the own map first`() {
        val keys = ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot(), "5")

        // 16414 wins for Red and volume; keys only on the Touch and Companion maps are added.
        assertEquals("Red", keys.getValue("Red").pressCommand)
        assertEquals("9", keys.getValue("Red").pressDeviceId)
        assertEquals("VolumeUp", keys.getValue("VolumeUp").pressCommand)
        assertEquals("9", keys.getValue("VolumeUp").pressDeviceId)
        assertEquals("Green", keys.getValue("Green").pressCommand)
        assertEquals("Blue", keys.getValue("Blue").pressCommand)
        assertEquals("Menu", keys.getValue("Menu").pressCommand)
        assertEquals("Home", keys.getValue("Menu").holdCommand)
        assertEquals("2", keys.getValue("Number2").pressCommand)
        assertEquals("9", keys.getValue("Number2").pressDeviceId)
    }

    @Test
    fun `number pad is filled from Touch on-screen digits but ordinary digit soft buttons stay soft`() {
        val keys = ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot(), "5")

        assertEquals("1", keys.getValue("Number1").pressCommand)
        assertEquals("0", keys.getValue("Number0").pressCommand)
        assertTrue("Number1" in keys)
        assertFalse("Quick 1" in keys.values.map { it.buttonLabel })

        val soft = ActivityGraphBuilder.resolveActivitySoftButtons(snapshot(), "5")
        assertEquals(listOf("Quick 1"), soft.filter { it.digit == null }.map { it.label })
        assertEquals(setOf(0, 1), soft.mapNotNull { it.digit }.toSet())
    }

    @Test
    fun `more keys layout follows the web number pad condition and key order`() {
        val withKeys = RemoteKeyLayout.from(ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot(), "5"))
        assertTrue(withKeys.showNumberPad)
        assertEquals(
            listOf("1", "2", "3", "4", "5", "6", "7", "8", "9", "–", "0", "Enter"),
            withKeys.numberKeys.map { it.label },
        )
        assertEquals(listOf("Red", "Green", "Yellow", "Blue"), withKeys.colourKeys.map { it.label })
        assertTrue(withKeys.colourKeys.all { it.mapped })

        val withoutKeys = RemoteKeyLayout.from(ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot(), "6"))
        assertFalse(withoutKeys.showNumberPad)
        assertTrue("The colour row stays visible, dimmed, like the web", withoutKeys.colourKeys.isNotEmpty())
        assertTrue(withoutKeys.colourKeys.none { it.mapped })
    }

    @Test
    fun `real hub fixture with TV number and colour commands matches the web remote`() {
        val fixture = locateFixture()
        val snapshot = ActivityGraphBuilder.parseConfigSnapshot(fixture)
        val smartTv = ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot, "48113650")
        val layout = RemoteKeyLayout.from(smartTv)

        assertTrue(layout.showNumberPad)
        assertEquals("74521691", smartTv.getValue("Red").pressDeviceId)
        assertEquals("Red", smartTv.getValue("Red").pressCommand)
        assertEquals("Blue", smartTv.getValue("Blue").pressCommand)
        assertEquals("0", smartTv.getValue("Number0").pressCommand)
        assertEquals("74521691", smartTv.getValue("Number0").pressDeviceId)
        assertTrue(layout.colourKeys.all { it.mapped })

        // A fixture activity without colour keys still gets its number pad.
        val shield = ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot, "48113644")
        assertTrue(RemoteKeyLayout.from(shield).showNumberPad)
        assertTrue(RemoteKeyLayout.from(shield).colourKeys.none { it.mapped })
        assertFalse(RemoteKeyLayout.from(shield).colourKeys.isEmpty())

        // No number or colour mappings at all: no number pad.
        val music = ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot, "49051068")
        assertFalse(RemoteKeyLayout.from(music).showNumberPad)
    }

    private fun locateFixture(): JsonObject {
        var dir: java.io.File? = java.io.File(System.getProperty("user.dir")).absoluteFile
        repeat(8) {
            val candidate = java.io.File(dir, "tools/webui-sim/fixtures/activity-config.json")
            if (candidate.isFile) return Json.parseToJsonElement(candidate.readText()).jsonObject
            dir = dir?.parentFile
        }
        error("tools/webui-sim/fixtures/activity-config.json not found above ${System.getProperty("user.dir")}")
    }

    // #461: a Bluetooth Shield in a streamer activity. Its Touch map spells
    // the D-pad keys "Up"/"OK", and the activity maps carry no Direction or
    // Select hard keys at all in some setups — the device page's arrows work
    // (matched by alias against the device's own commands), so the activity
    // remote must resolve the same keys the same way.
    private fun shieldFixture(spellArrowsOnTouch: Boolean): JsonObject = Json.parseToJsonElement(
        """
        {
          "revision": "r",
          "activityList": {"Activities": [
            {"Id-": 7, "Name": "Watch Shield TV", "Roles": [
              {"__type": "DisplayActivityRole", "DeviceId-": 12},
              {"__type": "PlayMovieActivityRole", "DeviceId-": 11},
              {"__type": "VolumeActivityRole", "DeviceId-": 13}
            ]}
          ]},
          "functionList": {},
          "deviceList": {"DevicesWithFeatures": [
            {"Device": {"Id-": 11, "Name": "NVIDIA SHIELD TV Pro"},
             "Commands": [
               {"Name": "DirectionUp", "FunctionId-": 65}, {"Name": "DirectionDown", "FunctionId-": 62},
               {"Name": "DirectionLeft", "FunctionId-": 63}, {"Name": "DirectionRight", "FunctionId-": 64},
               {"Name": "Select", "FunctionId": 139}, {"Name": "Play"}, {"Name": "Home"}
             ]},
            {"Device": {"Id-": 12, "Name": "Sony TV"},
             "Commands": [{"Name": "Play"}, {"Name": "VolumeUp"}, {"Name": "VolumeDown"}]},
            {"Device": {"Id-": 13, "Name": "Soundbar"},
             "Commands": [{"Name": "VolumeUp"}, {"Name": "VolumeDown"}, {"Name": "Mute"}]}
          ]},
          "mapList": {"ButtonMaps": [
            {"ActivityId-": 7, "ButtonMapIdentifier": "16414Activity7", "__type": "ActivityButtonMap", "Buttons": [
              {"__type": "HardRemoteButton", "ButtonKey": "Play",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 12, "CommandName": "Play", "FunctionId-": 1}},
              {"__type": "HardRemoteButton", "ButtonKey": "VolumeUp",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 13, "CommandName": "VolumeUp", "FunctionId-": 2}}
            ]},
            {"ActivityId-": 7, "ButtonMapIdentifier": "16417Activity7", "__type": "ActivityButtonMap", "Buttons": [
              ${if (spellArrowsOnTouch) """
              {"__type": "HardRemoteButton", "ButtonKey": "Up",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 11, "CommandName": "DirectionUp", "FunctionId-": 65}},
              {"__type": "HardRemoteButton", "ButtonKey": "OK",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 11, "CommandName": "Select", "FunctionId-": 139}},
              """ else ""}
              {"__type": "HardRemoteButton", "ButtonKey": "Menu",
               "ButtonAction": {"__type": "ButtonCommandAction", "DeviceId-": 11, "CommandName": "Menu", "FunctionId-": 3}}
            ]}
          ]}
        }
        """.trimIndent(),
    ).jsonObject

    @Test
    fun `Touch label spellings of the D-pad keys resolve on the activity remote`() {
        val keys = ActivityGraphBuilder.resolveActivityRemoteKeyMap(
            ActivityGraphBuilder.parseConfigSnapshot(shieldFixture(spellArrowsOnTouch = true)), "7",
        )

        assertEquals("11", keys.getValue("DirectionUp").pressDeviceId)
        assertEquals("DirectionUp", keys.getValue("DirectionUp").pressCommand)
        assertEquals("Select", keys.getValue("Select").pressCommand)
    }

    @Test
    fun `missing navigation keys are filled from the activity streamer like the device page`() {
        val keys = ActivityGraphBuilder.resolveActivityRemoteKeyMap(
            ActivityGraphBuilder.parseConfigSnapshot(shieldFixture(spellArrowsOnTouch = false)), "7",
        )

        for (key in listOf("DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight")) {
            assertEquals("$key fills from the Shield", "11", keys.getValue(key).pressDeviceId)
            assertEquals("$key sends the Shield command of the same name", key, keys.getValue(key).pressCommand)
        }
        assertEquals("Select", keys.getValue("Select").pressCommand)
        assertEquals("11", keys.getValue("Select").pressDeviceId)
        // Keys the maps do set keep their mapped device.
        assertEquals("12", keys.getValue("Play").pressDeviceId)
        assertEquals("13", keys.getValue("VolumeUp").pressDeviceId)
    }

    @Test
    fun `unknown activity has no keys and no number pad`() {
        val keys = ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot(), "999")
        assertTrue(keys.isEmpty())
        assertFalse(RemoteKeyLayout.from(keys).showNumberPad)
        assertNull(keys["Red"])
    }
}
