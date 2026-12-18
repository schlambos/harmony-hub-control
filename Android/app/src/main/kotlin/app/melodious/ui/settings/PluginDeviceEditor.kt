package app.melodious.ui.settings

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.model.PluginPairingModel
import java.util.UUID
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.put

private fun visible(field: JsonObject, values: JsonObject): Boolean {
    val rule = field["visibleWhen"] as? JsonObject ?: return true
    val actual = values[rule.pluginText("fieldId")]
    val expected = rule["equals"]
    return actual == expected || (actual is JsonPrimitive && expected is JsonPrimitive &&
        actual.isString && !expected.isString && actual.doubleOrNull != null &&
        actual.doubleOrNull == expected.doubleOrNull)
}

private fun buildValues(schema: List<JsonObject>, values: JsonObject): JsonObject = buildJsonObject {
    schema.filter { visible(it, values) }.forEach { field ->
        val id = field.pluginText("id")
        val current = values[id] ?: field["default"]
        val value = when (field.pluginText("kind")) {
            "boolean" -> JsonPrimitive((current as? JsonPrimitive)?.booleanOrNull == true)
            "number" -> (current as? JsonPrimitive)?.doubleOrNull?.takeIf { it.isFinite() }?.let(::JsonPrimitive)
            "rows" -> JsonArray((current as? JsonArray).orEmpty().mapNotNull { row ->
                (row as? JsonObject)?.let { buildValues(field.pluginObjects("fields"), it) }
            })
            "text", "ip", "mac", "enum", "secret" -> (current as? JsonPrimitive)?.takeIf { it.content.isNotEmpty() }
            else -> null
        }
        if (value != null) put(id, value)
    }
}

@Composable
internal fun PluginDeviceEditor(
    endpoint: HubEndpoint,
    pluginId: String,
    manifest: JsonObject,
    type: JsonObject,
    existing: JsonObject?,
    busy: Boolean,
    onCancel: () -> Unit,
    onSave: (JsonObject) -> Unit,
) {
    var name by remember { mutableStateOf(existing?.pluginText("name").orEmpty()) }
    var values by remember { mutableStateOf((existing?.get("values") as? JsonObject) ?: JsonObject(emptyMap())) }
    val schema = type.pluginObjects("settings")
    val id = remember { existing?.pluginText("deviceId") ?: UUID.randomUUID().toString() }
    var pairingBusy by remember { mutableStateOf(false) }
    val pairing = type["pairing"] as? JsonObject
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        OutlinedTextField(
            value = name, onValueChange = { if (it.length <= 64) name = it },
            label = { Text("Device name") }, enabled = !busy, singleLine = true,
            modifier = Modifier.fillMaxWidth(),
        )
        if (PluginPairingModel.usesRadio(manifest)) Text(PluginPairingModel.RADIO_NOTICE)
        SettingsFields(schema, values, !busy && !pairingBusy) { values = it }
        if (pairing != null && pairing.pluginText("mode") != "none") {
            PluginPairing(
                endpoint = endpoint,
                pluginId = pluginId,
                type = type,
                params = {
                    buildJsonObject {
                        put("typeId", type.pluginText("id"))
                        put("deviceId", id)
                        put("name", name.trim())
                        put("values", buildValues(schema, values))
                    }
                },
                onPaired = { paired -> values = JsonObject(values + paired) },
                onBusy = { pairingBusy = it },
            )
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Button(onClick = {
                onSave(buildJsonObject {
                    put("pluginId", pluginId)
                    put("typeId", type.pluginText("id"))
                    put("deviceId", id)
                    put("name", name.trim())
                    existing?.let { put("revision", it.pluginText("revision")) }
                    put("values", buildValues(schema, values))
                })
            }, enabled = !busy && !pairingBusy && name.isNotBlank()) {
                Text(if (existing == null) "Add device" else "Save settings")
            }
            TextButton(onClick = onCancel, enabled = !busy && !pairingBusy) { Text("Cancel") }
        }
    }
}

@Composable
private fun SettingsFields(
    schema: List<JsonObject>,
    values: JsonObject,
    enabled: Boolean,
    onChange: (JsonObject) -> Unit,
) {
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        schema.filter { visible(it, values) }.forEach { field ->
            val id = field.pluginText("id")
            val label = field.pluginText("label")
            val fieldKind = field.pluginText("kind")
            val value = values[id] ?: field["default"]
            fun assign(next: JsonElement) = onChange(JsonObject(values + (id to next)))
            when (fieldKind) {
                "boolean" -> Row(
                    Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween,
                ) {
                    Text(label, Modifier.weight(1f))
                    Switch(checked = (value as? JsonPrimitive)?.booleanOrNull == true,
                        onCheckedChange = { assign(JsonPrimitive(it)) }, enabled = enabled)
                }
                "enum" -> ChoiceField(field, (value as? JsonPrimitive)?.content, enabled) { assign(JsonPrimitive(it)) }
                "rows" -> {
                    val entries = (value as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }
                    val max = (field["maxRows"] as? JsonPrimitive)?.intOrNull ?: 0
                    Text(label)
                    entries.forEachIndexed { index, row ->
                        Column(Modifier.padding(start = 12.dp)) {
                            SettingsFields(field.pluginObjects("fields"), row, enabled) { changed ->
                                assign(JsonArray(entries.mapIndexed { i, old -> if (i == index) changed else old }))
                            }
                            TextButton(onClick = {
                                assign(JsonArray(entries.filterIndexed { i, _ -> i != index }))
                            }, enabled = enabled) { Text("Remove row ${index + 1}") }
                        }
                    }
                    TextButton(onClick = { assign(JsonArray(entries + JsonObject(emptyMap()))) },
                        enabled = enabled && entries.size < max) { Text("Add row") }
                }
                "text", "ip", "mac", "number", "secret" -> OutlinedTextField(
                    value = (value as? JsonPrimitive)?.content.orEmpty(),
                    onValueChange = {
                        val max = (field["maxLength"] as? JsonPrimitive)?.intOrNull ?: 256
                        if (it.length <= max) assign(JsonPrimitive(it))
                    },
                    label = { Text(label) },
                    placeholder = if (fieldKind == "secret" && value is JsonObject) {{ Text("Configured") }} else null,
                    singleLine = true,
                    enabled = enabled,
                    keyboardOptions = KeyboardOptions(keyboardType = when (fieldKind) {
                        "number", "ip" -> KeyboardType.Decimal
                        "secret" -> KeyboardType.Password
                        else -> KeyboardType.Text
                    }),
                    visualTransformation = if (fieldKind == "secret") PasswordVisualTransformation() else VisualTransformation.None,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        }
    }
}

@Composable
private fun ChoiceField(field: JsonObject, current: String?, enabled: Boolean, choose: (String) -> Unit) {
    var open by remember { mutableStateOf(false) }
    val choices = field.pluginObjects("choices")
    val label = field.pluginText("label")
    val selected = choices.find { it.pluginText("id") == current }?.pluginText("label")
    Column {
        Text(label)
        Box {
            OutlinedButton(onClick = { open = true }, enabled = enabled) { Text(selected ?: "Choose $label") }
            DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
                choices.forEach { option ->
                    DropdownMenuItem(text = { Text(option.pluginText("label")) }, onClick = {
                        choose(option.pluginText("id"))
                        open = false
                    })
                }
            }
        }
    }
}
