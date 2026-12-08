package app.melodious

import androidx.activity.ComponentActivity
import androidx.compose.material3.MaterialTheme
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import app.melodious.protocol.graph.ActivityGraphBuilder
import app.melodious.protocol.model.SoftButton
import app.melodious.ui.components.Haptics
import app.melodious.ui.remote.MoreKeysSheet
import app.melodious.ui.remote.RemoteController
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "w390dp-h700dp")
class MoreKeysSheetTest {
    @get:Rule val compose = createAndroidComposeRule<ComponentActivity>()

    @Test
    fun `a long activity screen does not hide mapped colours and digits`() {
        // Like the reporter's paired screen remote: app and Touch activity maps,
        // with 28 custom on-screen buttons ahead of the mapped keypad.
        val snapshot = ActivityGraphBuilder.parseConfigSnapshot(Json.parseToJsonElement("""
            {"mapList":{"ButtonMaps":[
              {"__type":"ActivityButtonMap","ActivityId-":5,"ButtonMapIdentifier":"16414Activity5","Buttons":[
                {"__type":"HardRemoteButton","ButtonKey":"Red","ButtonAction":{"DeviceId-":8,"CommandName":"Run"}}
              ]},
              {"__type":"ActivityButtonMap","ActivityId-":5,"ButtonMapIdentifier":"16417Activity5","Buttons":[
                {"__type":"SoftRemoteButton","FunctionGroupType":2,"TextOnRemote":"1",
                 "ButtonAction":{"__type":"ButtonCommandAction","DeviceId-":9,"CommandName":"1"}}
              ]}
            ]}}
        """.trimIndent()).jsonObject)
        val keys = ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot, "5")
        val extras = List(28) { index -> SoftButton("TV shortcut ${index + 1}", "9", "TV", "Shortcut$index") }
        val sent = mutableListOf<String>()

        compose.setContent {
            MaterialTheme {
                val controller = RemoteController(
                    keys, Haptics(LocalView.current, enabled = false),
                    press = { key, _ -> sent.add(keys.getValue(key).pressCommand) },
                    holdStart = {}, holdEnd = {},
                )
                MoreKeysSheet(
                    title = "Watch TV", controller = controller, devices = emptyList(),
                    onSendDeviceCommand = { _, _ -> }, onDismiss = {}, softButtons = extras,
                )
            }
        }

        compose.onNodeWithText("TV shortcut 1").assertIsDisplayed()
        compose.onNodeWithContentDescription("Red").performScrollTo().assertIsDisplayed().performClick()
        compose.onNodeWithContentDescription("1").performScrollTo().assertIsDisplayed().performClick()
        compose.runOnIdle { assertEquals(listOf("Run", "1"), sent) }
    }
}
