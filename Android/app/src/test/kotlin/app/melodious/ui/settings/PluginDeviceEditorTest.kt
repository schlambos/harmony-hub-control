package app.melodious.ui.settings

import androidx.activity.ComponentActivity
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.ui.Modifier
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextReplacement
import app.melodious.protocol.model.HubEndpoint
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.double
import kotlinx.serialization.json.put
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "w390dp-h2400dp")
class PluginDeviceEditorTest {
    @get:Rule val compose = createAndroidComposeRule<ComponentActivity>()

    private val type = buildJsonObject {
        put("id", "rowfixture")
        put("label", "Row fixture")
        put("settings", buildJsonArray {
            add(buildJsonObject {
                put("id", "commands")
                put("label", "Commands")
                put("kind", "rows")
                put("maxRows", 32)
                put("fields", buildJsonArray {
                    add(buildJsonObject {
                        put("id", "label")
                        put("label", "Label")
                        put("kind", "text")
                        put("maxLength", 48)
                    })
                    add(buildJsonObject {
                        put("id", "slot")
                        put("label", "Slot")
                        put("kind", "enum")
                        put("choices", buildJsonArray {
                            repeat(32) { index ->
                                add(buildJsonObject {
                                    put("id", "cmd${index + 1}")
                                    put("label", "Command ${index + 1}")
                                })
                            }
                        })
                    })
                    add(buildJsonObject {
                        put("id", "value")
                        put("label", "Value")
                        put("kind", "text")
                        put("maxLength", 2048)
                    })
                })
            })
            add(buildJsonObject {
                put("id", "port")
                put("label", "Port")
                put("kind", "number")
                put("default", 80)
                put("min", 1)
                put("max", 65535)
            })
        })
    }

    private fun existing() = buildJsonObject {
        put("deviceId", "dev1")
        put("revision", "r1")
        put("name", "Row device")
        put("values", buildJsonObject {
            put("commands", buildJsonArray {
                repeat(31) { index ->
                    add(buildJsonObject {
                        put("label", "Row ${index + 1}")
                        put("slot", "cmd${index + 1}")
                        put("value", if (index == 0) "old" else "")
                    })
                }
            })
        })
    }

    @Test
    fun `rows render and save at 32 rows and 2048 characters`() {
        var saved: JsonObject? = null
        compose.setContent {
            MaterialTheme {
                Column(Modifier.verticalScroll(rememberScrollState())) {
                    PluginDeviceEditor(
                        endpoint = HubEndpoint(name = "Test hub", host = "127.0.0.1"),
                        pluginId = "example.rowcommands",
                        manifest = JsonObject(emptyMap()),
                        type = type,
                        existing = existing(),
                        busy = false,
                        onCancel = {},
                        onSave = { saved = it },
                    )
                }
            }
        }

        compose.onNodeWithText("Add row").performScrollTo().assertIsEnabled().performClick()
        compose.onNodeWithText("Add row").performScrollTo().assertIsNotEnabled()
        compose.onNodeWithText("Remove row 32").performScrollTo().assertIsEnabled()

        val limit = "x".repeat(2048)
        compose.onNodeWithText("old").performTextReplacement(limit)
        compose.onNodeWithText(limit).performTextReplacement("y".repeat(2049))
        compose.onNodeWithText(limit).assertExists()
        compose.onNodeWithText("Save settings").performScrollTo().performClick()

        compose.runOnIdle {
            val values = saved!!["values"]!!.jsonObject
            val commands = values["commands"]!!.jsonArray
            assertEquals(32, commands.size)
            assertEquals(80.0, values["port"]!!.jsonPrimitive.double, 0.0)
            assertEquals(limit, commands[0].jsonObject["value"]!!.jsonPrimitive.content)
        }
    }
}
