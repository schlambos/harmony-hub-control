package app.melodious.ui.settings

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.unit.dp
import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.model.PluginPairingModel
import app.melodious.protocol.rest.CodexHubRestClient
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put

/** Generic manifest-driven pair control used by the Android plugin editor. */
@Composable
internal fun PluginPairing(
    endpoint: HubEndpoint,
    pluginId: String,
    type: JsonObject,
    params: () -> JsonObject,
    onPaired: (JsonObject) -> Unit,
    onBusy: (Boolean) -> Unit,
) {
    val client = remember { CodexHubRestClient() }
    val scope = rememberCoroutineScope()
    var busy by remember { mutableStateOf(false) }
    var status by remember { mutableStateOf("") }
    var sessionId by remember { mutableStateOf("") }
    var attempt by remember { mutableStateOf(0) }
    var appliedSession by remember { mutableStateOf("") }

    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(PluginPairingModel.instruction(type), style = MaterialTheme.typography.bodyMedium)
        if (status.isNotEmpty()) Text(status, style = MaterialTheme.typography.bodyMedium)
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Button(onClick = {
                if (busy) return@Button
                attempt += 1
                val mine = attempt
                busy = true
                appliedSession = ""
                status = "Starting pairing…"
                onBusy(true)
                scope.launch {
                    try {
                        var view = PluginPairingModel.view(client.pluginPair(endpoint, pluginId, "start", params()))
                        sessionId = view.sessionId
                        while (attempt == mine) {
                            status = view.message
                            if (view.ok && view.sessionId.isNotEmpty() && appliedSession != view.sessionId) {
                                appliedSession = view.sessionId
                                onPaired(view.values)
                            }
                            if (view.done) break
                            delay(250)
                            if (attempt != mine) break
                            view = PluginPairingModel.view(client.pluginPair(
                                endpoint, pluginId, "status",
                                buildJsonObject { put("sessionId", sessionId) },
                            ))
                        }
                    } catch (cancelled: CancellationException) {
                        throw cancelled
                    } catch (error: Exception) {
                        if (attempt == mine) status = error.message ?: "Pairing failed. Try again."
                    } finally {
                        if (attempt == mine) {
                            busy = false
                            onBusy(false)
                        }
                    }
                }
            }, enabled = !busy) {
                Text(PluginPairingModel.actionLabel(type))
            }
            if (busy) {
                TextButton(onClick = {
                    attempt += 1
                    val current = sessionId
                    sessionId = ""
                    busy = false
                    status = "Pairing cancelled."
                    onBusy(false)
                    if (current.isNotEmpty()) {
                        scope.launch {
                            try {
                                client.pluginPair(endpoint, pluginId, "cancel", buildJsonObject {
                                    put("sessionId", current)
                                })
                            } catch (cancelled: CancellationException) {
                                throw cancelled
                            } catch (error: Exception) {
                                status = error.message ?: "Pairing could not be cancelled."
                            }
                        }
                    }
                }) { Text("Cancel pairing") }
            }
        }
    }
}
