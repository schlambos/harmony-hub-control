package app.melodious.ui.settings

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.model.PluginPairingModel
import app.melodious.protocol.rest.CodexHubRestClient
import app.melodious.protocol.rest.HubApiException
import app.melodious.ui.components.DetailPage
import app.melodious.ui.components.ListGroup
import app.melodious.ui.components.ListRow
import app.melodious.ui.components.SectionLabel
import java.io.InputStream
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull

private const val MAX_PACKAGE = 256 * 1024

internal fun JsonObject.pluginText(key: String): String = (get(key) as? JsonPrimitive)?.content.orEmpty()
internal fun JsonObject.pluginObjects(key: String): List<JsonObject> = (get(key) as? JsonArray)
    ?.mapNotNull { it as? JsonObject }.orEmpty()

private fun readPackage(input: InputStream): ByteArray {
    val buffer = ByteArray(MAX_PACKAGE + 1)
    var size = 0
    while (size < buffer.size) {
        val count = input.read(buffer, size, buffer.size - size)
        if (count == -1) break
        size += count
    }
    require(size <= MAX_PACKAGE) { "Choose a plugin package no larger than 256 KiB." }
    return buffer.copyOf(size)
}

private data class PluginRow(val manifest: JsonObject, val rollback: Boolean)
private data class PendingPackage(val bytes: ByteArray, val manifest: JsonObject)
private data class PendingChange(val plugin: PluginRow, val rollback: Boolean)
private data class SelectedDevices(val manifest: JsonObject, val devices: List<JsonObject>)
private data class DeviceForm(val type: JsonObject, val existing: JsonObject? = null)

private val healthLabels = mapOf(
    "ready" to "Ready",
    "starting" to "Starting",
    "stopping" to "Stopping",
    "backoff" to "Restarting",
    "quarantined" to "Stopped after repeated failures",
)

private fun message(error: Exception): String = when (error.message) {
    "bad_manifest" -> "The package manifest is invalid or unsupported."
    "bad_package" -> "Choose a Melodious plugin package (.mpk)."
    "health_failed" -> "The plugin did not pass its health check. The installed version was kept."
    "insufficient_memory" -> "This hub does not have enough memory to run plugins."
    "low_flash" -> "The hub does not have enough free storage to stage the package."
    "package_busy" -> "Another plugin change is in progress."
    "plugin_service_unavailable" -> "Plugin management is unavailable on this hub."
    "wrong_architecture" -> "This package isn't built for the Harmony Hub."
    else -> if ((error as? HubApiException)?.statusCode == 404) {
        "This hub software does not support device plugins."
    } else error.message ?: "The plugin request failed."
}

@Composable
fun PluginsScreen(endpoint: HubEndpoint?, onBack: () -> Unit) {
    DetailPage(title = "Plugins", onBack = onBack) { pad ->
        Column(
            Modifier.padding(pad).fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            if (endpoint == null) Text("Connect to a hub to manage plugins.")
            else key(endpoint) { PluginManager(endpoint) }
        }
    }
}

@Composable
@OptIn(ExperimentalLayoutApi::class)
private fun PluginManager(endpoint: HubEndpoint) {
    val client = remember { CodexHubRestClient() }
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var plugins by remember { mutableStateOf<List<PluginRow>?>(null) }
    var health by remember { mutableStateOf(emptyMap<String, String>()) }
    var pending by remember { mutableStateOf<PendingPackage?>(null) }
    var change by remember { mutableStateOf<PendingChange?>(null) }
    var selected by remember { mutableStateOf<SelectedDevices?>(null) }
    var form by remember { mutableStateOf<DeviceForm?>(null) }
    var busy by remember { mutableStateOf(false) }
    var status by remember { mutableStateOf("") }

    suspend fun load() {
        plugins = client.getPlugins(endpoint).pluginObjects("plugins").mapNotNull { element ->
            val manifest = element["manifest"] as? JsonObject ?: return@mapNotNull null
            PluginRow(manifest, (element["rollback"] as? JsonPrimitive)?.booleanOrNull == true)
        }
        health = try {
            client.getPluginHealth(endpoint).pluginObjects("workers").associate { it.pluginText("id") to it.pluginText("health") }
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (_: HubApiException) {
            emptyMap()
        }
    }

    suspend fun loadDevices(manifest: JsonObject) {
        val rows = client.getPluginDevices(endpoint, manifest.pluginText("id")).pluginObjects("devices")
        selected = SelectedDevices(manifest, rows)
    }

    fun run(operation: suspend () -> Unit) {
        if (busy) return
        busy = true
        status = "Checking the hub…"
        scope.launch {
            try {
                operation()
                status = ""
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                status = message(error)
            } finally {
                busy = false
            }
        }
    }

    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) run {
            val bytes = withContext(Dispatchers.IO) {
                context.contentResolver.openInputStream(uri)?.use(::readPackage)
                    ?: error("Couldn't open the selected package.")
            }
            val metadata = client.uploadPlugin(endpoint, bytes, inspect = true)
            val manifest = metadata["manifest"] as? JsonObject ?: error("The hub did not return a manifest.")
            pending = PendingPackage(bytes, manifest)
        }
    }

    LaunchedEffect(endpoint) { run { load() } }
    Button(onClick = { picker.launch(arrayOf("*/*")) }, enabled = !busy && pending == null) {
        Text("Choose a plugin package")
    }
    if (status.isNotEmpty()) Text(status, style = MaterialTheme.typography.bodyMedium)
    SectionLabel("Installed")
    if (plugins?.isEmpty() == true) Text("No plugins installed.")
    plugins?.forEach { item ->
        val manifest = item.manifest
        val readiness = healthLabels[health[manifest.pluginText("id")]] ?: "Health unavailable"
        ListGroup {
            ListRow(title = manifest.pluginText("name"),
                subtitle = "${manifest.pluginText("publisher")} · ${manifest.pluginText("version")} · $readiness")
            FlowRow(Modifier.padding(horizontal = 12.dp)) {
                TextButton(onClick = {
                    form = null
                    run { loadDevices(manifest) }
                }, enabled = !busy) { Text("Devices") }
                if (item.rollback) {
                    TextButton(onClick = { change = PendingChange(item, rollback = true) }, enabled = !busy) {
                        Text("Roll back")
                    }
                }
                TextButton(onClick = { change = PendingChange(item, rollback = false) }, enabled = !busy) {
                    Text("Remove")
                }
            }
        }
    }
    OutlinedButton(onClick = { run { load() } }, enabled = !busy) { Text("Refresh health") }

    selected?.let { deviceList ->
        SectionLabel("${deviceList.manifest.pluginText("name")} devices")
        val types = deviceList.manifest.pluginObjects("types")
        types.forEach { type ->
            ListRow(title = type.pluginText("label"), trailing = {
                TextButton(onClick = { form = DeviceForm(type) }, enabled = !busy) { Text("Add device") }
            })
        }
        deviceList.devices.forEach { device ->
            val type = types.find { it.pluginText("id") == device.pluginText("typeId") }
            ListRow(title = device.pluginText("name"), trailing = {
                TextButton(onClick = {
                    if (type != null) form = DeviceForm(type, device)
                }, enabled = !busy && type != null) { Text("Settings") }
            })
        }
        form?.let { edit ->
            key(edit) {
                PluginDeviceEditor(
                    endpoint = endpoint,
                    pluginId = deviceList.manifest.pluginText("id"),
                    manifest = deviceList.manifest,
                    type = edit.type, existing = edit.existing,
                    busy = busy, onCancel = { form = null },
                    onSave = { values ->
                        run {
                            client.savePluginDevice(endpoint, values)
                            form = null
                            loadDevices(deviceList.manifest)
                        }
                    },
                )
            }
        }
    }

    pending?.let { candidate ->
        val manifest = candidate.manifest
        val label = if (plugins.orEmpty().any { it.manifest.pluginText("id") == manifest.pluginText("id") }) "Update" else "Install"
        AlertDialog(
            onDismissRequest = { pending = null },
            title = { Text("$label ${manifest.pluginText("name")}?") },
            text = {
                val types = manifest.pluginObjects("types").joinToString(", ") { it.pluginText("label") }
                val radio = if (PluginPairingModel.usesRadio(manifest)) "\n\n${PluginPairingModel.RADIO_NOTICE}." else ""
                Text("${manifest.pluginText("publisher")} · Version ${manifest.pluginText("version")}\n" +
                    "$types · ${candidate.bytes.size} bytes$radio\n\nThis package runs native code on your hub.")
            },
            confirmButton = {
                TextButton(onClick = {
                    pending = null
                    run { client.uploadPlugin(endpoint, candidate.bytes, inspect = false); load() }
                }) { Text(label) }
            },
            dismissButton = { TextButton(onClick = { pending = null }) { Text("Cancel") } },
        )
    }
    change?.let { requested ->
        val label = if (requested.rollback) "Roll back" else "Remove"
        val manifest = requested.plugin.manifest
        AlertDialog(
            onDismissRequest = { change = null },
            title = { Text("$label ${manifest.pluginText("name")}?") },
            text = { Text(if (requested.rollback) "Activate the previous version." else "Removing ${manifest.pluginText("name")} forgets its paired devices: they stop working and their sign-ins are deleted. Your device records and remote maps are kept; reinstalling needs pairing again.") },
            confirmButton = {
                TextButton(onClick = {
                    change = null
                    run {
                        client.changePlugin(endpoint, manifest.pluginText("id"), requested.rollback)
                        selected = null
                        form = null
                        load()
                    }
                }) { Text(label) }
            },
            dismissButton = { TextButton(onClick = { change = null }) { Text("Cancel") } },
        )
    }
}
