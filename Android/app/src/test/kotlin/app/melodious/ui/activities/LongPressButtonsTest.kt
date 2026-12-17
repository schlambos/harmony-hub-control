package app.melodious.ui.activities

import androidx.activity.ComponentActivity
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.test.longClick
import app.melodious.protocol.graph.ActivityGraphBuilder
import app.melodious.protocol.graph.SoftButtonAction
import app.melodious.protocol.graph.SoftButtonDraft
import app.melodious.protocol.graph.SoftHoldAction
import app.melodious.protocol.graph.TouchScreenGraph
import app.melodious.protocol.model.DeviceCommand
import app.melodious.protocol.model.HubActivity
import app.melodious.protocol.model.HubDevice
import app.melodious.protocol.model.SoftButton
import app.melodious.protocol.model.WizardButtonMapping
import app.melodious.ui.components.Haptics
import app.melodious.ui.remote.MoreKeysSheet
import app.melodious.ui.remote.RemoteController
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "w390dp-h2400dp")
class LongPressButtonsTest {
    @get:Rule val compose = createAndroidComposeRule<ComponentActivity>()

    private val tv = HubDevice(
        id = "10",
        name = "LG TV",
        commands = listOf(
            DeviceCommand("1", 0),
            DeviceCommand("VolumeUp", 1),
            DeviceCommand("Home", 2),
            DeviceCommand("PowerToggle", 3),
        ),
    )

    @Test
    fun `CommandPickerSheet keeps first press open with Done for Standard and Separate Hold via Hold tab`() {
        var mapping by mutableStateOf<WizardButtonMapping?>(null)
        var dismissed = false
        compose.setContent {
            MaterialTheme {
                CommandPickerSheet(
                    title = "Number 1",
                    devices = listOf(tv),
                    current = mapping,
                    onPick = { dev, cmd ->
                        mapping = WizardButtonMapping(dev.id, cmd.name, cmd.functionId)
                    },
                    onPickHold = { dev, cmd ->
                        val base = mapping ?: return@CommandPickerSheet
                        mapping = base.copy(holdDeviceId = dev.id, holdCommandName = cmd.name, holdFunctionId = cmd.functionId)
                        dismissed = true
                    },
                    onClear = { mapping = null },
                    onDismiss = { dismissed = true },
                )
            }
        }

        // Before first command, Hold tab is disabled and Done is not shown.
        compose.onNodeWithText("Hold").assertIsNotEnabled()
        compose.onNodeWithText("1").performClick()

        // After first command, sheet stays open; both Done (Standard) and Hold (Separate Hold) are usable.
        compose.runOnIdle { assertEquals("1", mapping?.commandName) }
        compose.onNodeWithText("Done").assertIsDisplayed().assertIsEnabled()
        compose.onNodeWithText("Hold").assertIsEnabled().performClick()
        compose.onNodeWithText("Home").performClick()
        compose.runOnIdle {
            assertTrue(dismissed)
            assertEquals("1", mapping?.commandName)
            assertEquals("Home", mapping?.holdCommandName)
        }
    }

    @Test
    fun `ButtonSheet supports first command Separate Hold and Standard for on-screen digit`() {
        val saved = mutableListOf<SoftButtonDraft>()
        compose.setContent {
            MaterialTheme {
                ButtonSheet(
                    initial = null,
                    sequences = emptyList(),
                    activities = listOf(HubActivity(id = "200", name = "Movie Night", displayName = "Movie Night", type = 2)),
                    devices = listOf(tv),
                    onSave = { saved.add(it) },
                    onDelete = null,
                    onDismiss = {},
                )
            }
        }

        compose.onNodeWithText("1").performClick()
        compose.onNodeWithText("Separate Hold").assertIsDisplayed().performClick()
        compose.onNodeWithText("Home").performClick()
        compose.onNodeWithText("Done").performClick()

        compose.runOnIdle {
            assertEquals(1, saved.size)
            val draft = saved[0]
            assertEquals("custom", TouchScreenGraph.pressModeOf(draft))
            assertEquals("1", (draft.action as SoftButtonAction.Command).step.command)
            assertEquals("Home", (draft.longAction as SoftHoldAction.Command).step.command)
        }
    }

    @Test
    fun `ButtonSheet supports Standard hold on first command for on-screen button`() {
        val saved = mutableListOf<SoftButtonDraft>()
        compose.setContent {
            MaterialTheme {
                ButtonSheet(
                    initial = null,
                    sequences = emptyList(),
                    activities = listOf(HubActivity(id = "200", name = "Movie Night", displayName = "Movie Night", type = 2)),
                    devices = listOf(tv),
                    onSave = { saved.add(it) },
                    onDelete = null,
                    onDismiss = {},
                )
            }
        }

        compose.onNodeWithText("PowerToggle").performClick()
        compose.onNodeWithText("Standard").assertIsDisplayed().performClick()
        compose.onNodeWithText("Done").performClick()

        compose.runOnIdle {
            assertEquals(1, saved.size)
            assertEquals("standard", TouchScreenGraph.pressModeOf(saved[0]))
            assertNull(saved[0].longAction)
        }
    }

    @Test
    fun `MoreKeysSheet displays and sends both press and hold for Android number pad and colour keys`() {
        val snapshot = ActivityGraphBuilder.parseConfigSnapshot(Json.parseToJsonElement("""
            {"mapList":{"ButtonMaps":[
              {"__type":"ActivityButtonMap","ActivityId-":5,"ButtonMapIdentifier":"16414Activity5","Buttons":[
                {"__type":"HardRemoteButton","ButtonKey":"Red","ButtonAction":{"DeviceId-":8,"CommandName":"Run"},"ButtonLongPressAction":{"DeviceId-":8,"CommandName":"Stop","EventType":2}},
                {"__type":"HardRemoteButton","ButtonKey":"Green","ButtonAction":{"DeviceId-":8,"CommandName":"Green"}},
                {"__type":"HardRemoteButton","ButtonKey":"Number1","FunctionGroupType":2,"ButtonAction":{"DeviceId-":9,"CommandName":"1"},"ButtonLongPressAction":{"DeviceId-":9,"CommandName":"Home","EventType":2}},
                {"__type":"HardRemoteButton","ButtonKey":"Number0","FunctionGroupType":2,"ButtonAction":{"DeviceId-":9,"CommandName":"0"}}
              ]}
            ]}}
        """.trimIndent()).jsonObject)
        val keys = ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot, "5")
        val events = mutableListOf<String>()

        compose.setContent {
            MaterialTheme {
                val controller = RemoteController(
                    keys, Haptics(LocalView.current, enabled = false),
                    press = { key, long ->
                        val resolved = keys.getValue(key)
                        val cmd = if (long) resolved.holdCommand else resolved.pressCommand
                        events.add("${if (long) "long" else "tap"}:$key:$cmd")
                    },
                    holdStart = { key -> events.add("holdStart:$key:${keys.getValue(key).pressCommand}") },
                    holdEnd = { events.add("holdEnd") },
                )
                MoreKeysSheet(
                    title = "Watch TV", controller = controller, devices = emptyList(),
                    onSendDeviceCommand = { _, _ -> }, onDismiss = {}, softButtons = emptyList(),
                )
            }
        }

        compose.onNodeWithContentDescription("Red").performScrollTo().assertIsDisplayed().performClick()
        compose.onNodeWithContentDescription("Green").performScrollTo().assertIsDisplayed().performClick()
        compose.onNodeWithContentDescription("1").performScrollTo().assertIsDisplayed().performClick()
        compose.onNodeWithContentDescription("0").performScrollTo().assertIsDisplayed().performClick()
        compose.onNodeWithContentDescription("1").performTouchInput { longClick() }

        compose.runOnIdle {
            assertEquals(listOf("tap:Red:Run", "tap:Green:Green", "tap:Number1:1", "tap:Number0:0", "long:Number1:Home"), events)
        }
    }
}
