package app.melodious.ui.settings

import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Schedule
import androidx.compose.material.icons.outlined.ErrorOutline
import androidx.compose.material3.AssistChip
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.melodious.protocol.catalog.DEFAULT_CLIENT_ID
import app.melodious.protocol.model.BluetoothSetup
import app.melodious.MelodiousUiState
import app.melodious.MelodiousViewModel
import app.melodious.SendStatus
import app.melodious.ui.components.ConfirmDialog
import app.melodious.ui.components.DetailPage
import app.melodious.ui.components.GroupDivider
import app.melodious.ui.components.ListGroup
import app.melodious.ui.components.ListRow
import app.melodious.ui.components.SectionLabel
import app.melodious.ui.components.StatusDot
import app.melodious.ui.components.SwitchRow
import app.melodious.ui.theme.MelodiousColors

// ============================================================================
// Settings › Bluetooth keyboard
// ============================================================================

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun BluetoothScreen(state: MelodiousUiState, viewModel: MelodiousViewModel, onBack: () -> Unit) {
    var profile by rememberSaveable { mutableStateOf(BluetoothSetup.DEFAULT_PROFILE) }
    var name by rememberSaveable { mutableStateOf(BluetoothSetup.DEFAULT_PAIRING_NAME) }
    var address by rememberSaveable { mutableStateOf("") }
    var pin by rememberSaveable { mutableStateOf("") }
    var scanTimeout by rememberSaveable { mutableStateOf("8") }
    var customKey by rememberSaveable { mutableStateOf("") }
    var gapMs by rememberSaveable { mutableStateOf("35") }
    var saveName by rememberSaveable { mutableStateOf("") }
    var saveAddress by rememberSaveable { mutableStateOf("") }
    var savePress by rememberSaveable { mutableStateOf("5") }
    var deleteDeviceId by rememberSaveable { mutableStateOf<String?>(null) }
    val helper = state.btTextHelperStatus

    androidx.compose.runtime.LaunchedEffect(Unit) { viewModel.refreshKeyboardStatus() }
    androidx.compose.runtime.LaunchedEffect(Unit) { viewModel.refreshBlePanel() }
    androidx.compose.runtime.LaunchedEffect(state.btAdapterStatus.detectedAddress) {
        if (address.isBlank() && state.btAdapterStatus.detectedAddress.isNotBlank()) {
            address = state.btAdapterStatus.detectedAddress
            saveAddress = state.btAdapterStatus.detectedAddress
        }
    }

    DetailPage(title = "Bluetooth keyboard", onBack = onBack) { pad ->
        Column(
            Modifier.padding(pad).fillMaxSize().imePadding().verticalScroll(rememberScrollState()).padding(horizontal = 16.dp, vertical = 8.dp),
            verticalArrangement = Arrangement.spacedBy(20.dp),
        ) {
            ListGroup {
                ListRow(
                    title = if (helper.live) "Connected" else "Not connected",
                    subtitle = when {
                        helper.live && helper.target.isNotBlank() -> "Typing goes to ${helper.target}"
                        helper.error.isNotBlank() -> helper.error
                        helper.remedy.isNotBlank() -> helper.remedy
                        else -> "Pair the hub with your TV or streaming box to type from your phone."
                    },
                    leading = { StatusDot(if (helper.live) MelodiousColors.Live else MaterialTheme.colorScheme.outline) },
                )
            }

            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                SectionLabel("Pair a new device")
                Text(
                    "1. Start pairing here.\n2. On your TV, open Bluetooth settings and pick the name below.",
                    fontSize = 14.sp,
                    lineHeight = 21.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Text("Keyboard profile", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.padding(start = 4.dp))
                BtProfilePicker(profile) { profile = it }
                OutlinedTextField(
                    value = name,
                    onValueChange = { name = it },
                    label = { Text("Name shown while pairing") },
                    supportingText = { Text("The hub shows this name on the TV. The default is “${BluetoothSetup.DEFAULT_PAIRING_NAME}”.") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    Button(
                        onClick = { viewModel.triggerBtPairing(profile, name) },
                        enabled = !state.btBusy,
                        modifier = Modifier.weight(1f).height(52.dp),
                    ) { Text("Start pairing") }
                    OutlinedButton(
                        onClick = viewModel::stopBtPairing,
                        enabled = !state.btBusy,
                        modifier = Modifier.weight(1f).height(52.dp),
                    ) { Text("Stop") }
                }
                Text(
                    "Start pairing registers the selected profile and makes the hub discoverable. " +
                        "Wait for its success reply before selecting the keyboard on the TV.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }

            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                SectionLabel("Find & connect")
                OutlinedTextField(
                    value = address,
                    onValueChange = { address = it },
                    label = { Text("Target Bluetooth address") },
                    placeholder = { Text("AA:BB:CC:DD:EE:FF") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = pin,
                    onValueChange = { pin = it },
                    label = { Text("PIN, if requested") },
                    placeholder = { Text("Up to 16 digits, only for legacy pairing") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = scanTimeout,
                    onValueChange = { scanTimeout = it },
                    label = { Text("Scan time (seconds)") },
                    supportingText = { Text("Clamped to 1–20.") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton(onClick = { viewModel.btScan(ble = true, timeoutSeconds = scanTimeout.toIntOrNull() ?: 8) }, enabled = !state.btBusy) { Text("Scan BLE") }
                    OutlinedButton(onClick = { viewModel.btScan(ble = false, timeoutSeconds = scanTimeout.toIntOrNull() ?: 8) }, enabled = !state.btBusy) { Text("Scan classic") }
                    Button(onClick = { viewModel.btConnect(profile, address, pin) }, enabled = !state.btBusy) { Text("Connect") }
                    OutlinedButton(onClick = { viewModel.btDisconnect(profile, address) }, enabled = !state.btBusy) { Text("Disconnect") }
                }
            }

            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                SectionLabel("Send keys & text")
                OutlinedTextField(
                    value = customKey,
                    onValueChange = { customKey = it },
                    label = { Text("Custom key or combo") },
                    placeholder = { Text("e.g. enter, f5, ctrl+l, alt+f4") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = gapMs,
                    onValueChange = { gapMs = it },
                    label = { Text("Gap between keys (ms)") },
                    supportingText = { Text("Clamped to 15–5000.") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                Button(
                    onClick = { viewModel.sendBtKey(profile, customKey, address, gapMs.toIntOrNull() ?: 35) },
                    enabled = !state.btBusy && customKey.isNotBlank(),
                    modifier = Modifier.fillMaxWidth().height(52.dp),
                ) { Text("Send key") }
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    BluetoothSetup.quickKeys.forEach { key ->
                        AssistChip(
                            onClick = { viewModel.sendBtKey(profile, key.code, address, gapMs.toIntOrNull() ?: 35) },
                            label = { Text(key.label) },
                            enabled = !state.btBusy,
                            modifier = Modifier.heightIn(min = 48.dp),
                        )
                    }
                }
                Text("OK and the media keys (Standard keyboard profile).", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    BluetoothSetup.tvKeys.forEach { key ->
                        AssistChip(
                            onClick = { viewModel.sendBtKey(profile, key.code, address, gapMs.toIntOrNull() ?: 35) },
                            label = { Text(key.label) },
                            enabled = !state.btBusy,
                            modifier = Modifier.heightIn(min = 48.dp),
                        )
                    }
                }
                Text(
                    "To type exact text, use the remote's Keyboard tab.",
                    fontSize = 13.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }

            BtStatusBlock(state)

            // USB Bluetooth LE dongle (hci1, W7). 3.0 is Linux 6.18 only: no
            // kernel-gated state; a dongle that is off or not answering yet
            // still says so. Disabled only while the hub hasn't answered.
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                SectionLabel("Bluetooth LE (USB dongle)")
                val ble = state.hubBle
                ListGroup {
                    SwitchRow(
                        title = "USB Bluetooth LE dongle",
                        subtitle = when {
                            ble == null -> if (state.isConnected) "Checking…" else "Connect to your hub to change this"
                            ble.enabled && ble.bound -> "On hci1 and ready. The built-in Bluetooth above is untouched."
                            ble.enabled -> "On, but no dongle is answering on hci1 yet. Check the powered OTG hub and restart the hub."
                            else -> "Uses a supported Realtek dongle in a powered OTG hub. Takes effect at the next restart."
                        },
                        checked = ble?.enabled == true,
                        enabled = state.isConnected && ble != null && !state.bleSaving,
                        onCheckedChange = viewModel::setBleEnabled,
                    )
                }
                if (ble?.enabled == true) {
                    Button(
                        onClick = viewModel::scanBleDevices,
                        enabled = !state.bleBusy,
                        modifier = Modifier.fillMaxWidth().height(52.dp),
                    ) { Text(if (state.bleBusy) "Scanning…" else "Scan for BLE devices") }
                    state.bleScanResults.forEach { dev ->
                        ListGroup {
                            ListRow(
                                title = dev.name.ifBlank { "(no name)" },
                                subtitle = listOfNotNull(
                                    dev.address,
                                    dev.rssi?.let { "$it dBm" },
                                ).joinToString(" — "),
                            )
                            GroupDivider()
                            ListRow(
                                title = "Pair",
                                subtitle = "Bond this device to the hub on hci1",
                                enabled = !state.bleBusy,
                                onClick = { viewModel.pairBleDevice(dev) },
                            )
                        }
                    }
                    if (state.bleBonds.isNotEmpty()) {
                        Text("Bonded", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                        state.bleBonds.forEach { bond ->
                            ListGroup {
                                ListRow(
                                    title = bond.address,
                                    subtitle = if (bond.secureConnections) "LE Secure Connections" else "Bonded",
                                )
                                GroupDivider()
                                ListRow(
                                    title = "Add as a Harmony device",
                                    subtitle = "Creates a Bluetooth LE device you can use in activities",
                                    onClick = { viewModel.addBleDeviceAsHarmony(bond) },
                                )
                            }
                        }
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        Button(
                            onClick = { viewModel.setBleHogp(true) },
                            enabled = !state.bleBusy,
                            modifier = Modifier.weight(1f).height(52.dp),
                        ) { Text("Start BLE keyboard pairing") }
                        Button(
                            onClick = { viewModel.setBleHogp(false) },
                            enabled = !state.bleBusy,
                            modifier = Modifier.weight(1f).height(52.dp),
                        ) { Text("Stop") }
                    }
                }
            }

            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                SectionLabel("Saved on the hub")
                Text(
                    "Save a connected target to reuse it and its keyboard scripts. A Standard keyboard target can also be published as a Harmony device.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                OutlinedTextField(
                    value = saveName,
                    onValueChange = { saveName = it },
                    label = { Text("Device name") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = saveAddress,
                    onValueChange = { saveAddress = it },
                    label = { Text("Bluetooth address") },
                    placeholder = { Text("AA:BB:CC:DD:EE:FF") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = savePress,
                    onValueChange = { savePress = it },
                    label = { Text("Key press duration (ms)") },
                    supportingText = { Text("How long each key stays down, 5–500. Separate from the gap between keys.") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                Button(
                    onClick = { viewModel.saveBtDevice(saveName, profile, saveAddress, savePress.toIntOrNull() ?: 5) },
                    enabled = !state.btBusy && saveName.isNotBlank() && BluetoothSetup.isValidAddress(saveAddress),
                    modifier = Modifier.fillMaxWidth().height(52.dp),
                ) { Text("Save device") }
                if (state.savedBtDevices.isEmpty()) {
                    Text(
                        "No saved Bluetooth devices yet. Pair and save a target above to store reusable commands.",
                        fontSize = 13.sp,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                } else {
                    state.savedBtDevices.forEach { dev ->
                        SavedBtDeviceCard(
                            device = dev,
                            busy = state.btBusy,
                            onSendCommand = { command -> viewModel.sendSavedBtCommand(dev.id, command) },
                            onDeleteCommand = { command -> viewModel.deleteBtCommand(dev.id, command) },
                            onSaveCommand = { name, script, delay -> viewModel.saveBtCommand(dev.id, name, script, delay) },
                            onSavePress = { press -> viewModel.saveBtDevicePress(dev, press) },
                            onToggleHarmony = { viewModel.setBtHarmonyDevice(dev.id, !dev.harmony) },
                            onDelete = { deleteDeviceId = dev.id },
                        )
                    }
                }
            }
            Spacer(Modifier.height(8.dp))
        }
    }

    state.savedBtDevices.firstOrNull { it.id == deleteDeviceId }?.let { dev ->
        ConfirmDialog(
            title = "Delete ${dev.name}?",
            text = "This removes the saved device and its keyboard commands from the hub.",
            confirmLabel = "Delete",
            destructive = true,
            onConfirm = { viewModel.deleteBtDevice(dev.id); deleteDeviceId = null },
            onDismiss = { deleteDeviceId = null },
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun BtProfilePicker(selected: String, onSelect: (String) -> Unit) {
    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        BluetoothSetup.profiles.forEach { profile ->
            FilterChip(
                selected = profile.type == selected,
                onClick = { onSelect(profile.type) },
                label = { Text(profile.label) },
                modifier = Modifier.heightIn(min = 40.dp),
            )
        }
    }
}

@Composable
private fun BtStatusBlock(state: MelodiousUiState) {
    if (state.btBusy || state.btStatusMessage.isNotBlank() || state.btRawOutput.isNotBlank()) {
        Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
            if (state.btBusy) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
                    Text("Working…", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
            if (state.btStatusMessage.isNotBlank()) {
                Text(
                    state.btStatusMessage,
                    fontSize = 13.sp,
                    color = if (state.btStatusError) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            if (state.btRawOutput.isNotBlank()) {
                SelectionContainer {
                    Text(
                        state.btRawOutput,
                        fontFamily = FontFamily.Monospace,
                        fontSize = 11.sp,
                        lineHeight = 16.sp,
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(16.dp))
                            .background(MaterialTheme.colorScheme.surfaceContainerLowest)
                            .padding(14.dp),
                    )
                }
            }
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun SavedBtDeviceCard(
    device: app.melodious.protocol.model.SavedBtDevice,
    busy: Boolean,
    onSendCommand: (String) -> Unit,
    onDeleteCommand: (String) -> Unit,
    onSaveCommand: (name: String, script: String, delayMs: Int) -> Unit,
    onSavePress: (pressMs: Int) -> Unit,
    onToggleHarmony: () -> Unit,
    onDelete: () -> Unit,
) {
    var expanded by rememberSaveable(device.id) { mutableStateOf(false) }
    var commandName by rememberSaveable(device.id) { mutableStateOf("") }
    var commandScript by rememberSaveable(device.id) { mutableStateOf("") }
    var commandDelay by rememberSaveable(device.id) { mutableStateOf("35") }
    var pressMs by rememberSaveable(device.id) { mutableStateOf(device.pressMs.toString()) }
    var deleteCommand by rememberSaveable(device.id) { mutableStateOf<String?>(null) }

    ListGroup {
        ListRow(
            title = device.name,
            subtitle = listOf(
                BluetoothSetup.labelFor(device.type),
                device.bdaddr.ifBlank { "no address" },
                "key press ${device.pressMs} ms",
                if (device.harmony) "Harmony device" else "",
            ).filter { it.isNotBlank() }.joinToString(" · "),
            trailing = { Text(if (expanded) "Hide" else "Edit", color = MaterialTheme.colorScheme.primary) },
            onClick = { expanded = !expanded },
        )
        if (expanded) {
            Column(
                Modifier.fillMaxWidth().padding(horizontal = 16.dp).padding(bottom = 16.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                if (device.scripts.isEmpty()) {
                    Text("No keyboard commands saved for this device yet.", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                device.scripts.forEach { script ->
                    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Column(Modifier.weight(1f)) {
                                Text(script.name, fontWeight = FontWeight.Medium)
                                Text("${script.delayMs} ms between keys", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                            }
                            OutlinedButton(onClick = { onSendCommand(script.name) }, enabled = !busy) { Text("Send") }
                            Spacer(Modifier.size(8.dp))
                            TextButton(onClick = { deleteCommand = script.name }, enabled = !busy) { Text("Delete") }
                        }
                        Text(
                            script.script,
                            fontFamily = FontFamily.Monospace,
                            fontSize = 11.sp,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                    GroupDivider()
                }
                SectionLabel("Key press", color = MaterialTheme.colorScheme.onSurfaceVariant)
                OutlinedTextField(
                    value = pressMs,
                    onValueChange = { pressMs = it },
                    label = { Text("Key press duration (ms)") },
                    supportingText = { Text("How long each key stays down, 5–500. Separate from the gap between keys.") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                Button(
                    onClick = { onSavePress(pressMs.toIntOrNull() ?: 5) },
                    enabled = !busy,
                    modifier = Modifier.fillMaxWidth().height(52.dp),
                ) { Text("Save press duration") }
                SectionLabel("New keyboard command", color = MaterialTheme.colorScheme.onSurfaceVariant)
                OutlinedTextField(
                    value = commandName,
                    onValueChange = { commandName = it },
                    label = { Text("Command name") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = commandDelay,
                    onValueChange = { commandDelay = it },
                    label = { Text("Gap between keys (ms)") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = commandScript,
                    onValueChange = { commandScript = it },
                    label = { Text("Keyboard script") },
                    placeholder = { Text("TEXT hello\nWAIT 300\nKEY enter\nCOMBO ctrl+l") },
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                Button(
                    onClick = {
                        onSaveCommand(commandName, commandScript, commandDelay.toIntOrNull() ?: 35)
                        commandName = ""
                        commandScript = ""
                    },
                    enabled = !busy && commandName.isNotBlank() && commandScript.isNotBlank(),
                    modifier = Modifier.fillMaxWidth().height(52.dp),
                ) { Text("Save command") }
                if (device.type == BluetoothSetup.DEFAULT_PROFILE) {
                    OutlinedButton(
                        onClick = onToggleHarmony,
                        enabled = !busy,
                        modifier = Modifier.fillMaxWidth().height(52.dp),
                    ) { Text(if (device.harmony) "Remove from Harmony" else "Add to Harmony") }
                } else {
                    Text(
                        "Only the Standard keyboard (Android TV / SHIELD) profile can be a Harmony device.",
                        fontSize = 12.sp,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                TextButton(
                    onClick = onDelete,
                    enabled = !busy,
                    modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp),
                ) { Text("Delete device", color = MaterialTheme.colorScheme.error) }
            }
        }
    }

    deleteCommand?.let { command ->
        ConfirmDialog(
            title = "Delete $command?",
            text = "This deletes the saved keyboard command from ${device.name}.",
            confirmLabel = "Delete",
            destructive = true,
            onConfirm = { onDeleteCommand(command); deleteCommand = null },
            onDismiss = { deleteCommand = null },
        )
    }
}

// ============================================================================
// Settings › Advanced
// ============================================================================

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun AdvancedScreen(state: MelodiousUiState, viewModel: MelodiousViewModel, onBack: () -> Unit) {
    var sweepDeviceId by rememberSaveable { mutableStateOf(state.devices.firstOrNull()?.id) }
    var sweepDelay by remember { mutableFloatStateOf(120f) }
    var sshKey by rememberSaveable { mutableStateOf("") }
    var clientId by rememberSaveable { mutableStateOf(state.logitechClientId) }
    var confirmReset by remember { mutableStateOf(false) }
    val sys = state.systemStatus

    DetailPage(title = "Advanced", onBack = onBack) { pad ->
        Column(
            Modifier.padding(pad).fillMaxSize().imePadding().verticalScroll(rememberScrollState()).padding(horizontal = 16.dp, vertical = 8.dp),
            verticalArrangement = Arrangement.spacedBy(24.dp),
        ) {
            Column {
                SectionLabel("Hub status")
                ListGroup {
                    StatusRow("Firmware", sys.firmware)
                    GroupDivider()
                    StatusRow("Up for", sys.uptime)
                    GroupDivider()
                    StatusRow("Memory", sys.memTotal.ifBlank { sys.memory.lineSequence().firstOrNull().orEmpty() })
                    GroupDivider()
                    StatusRow("Sign-in", sys.authMode)
                    GroupDivider()
                    StatusRow("Cloud services", if (sys.cloudBlocked) "Blocked" else "Allowed")
                    GroupDivider()
                    StatusRow("Live updates", if (state.hbusConnected) "On (port 8088)" else "Off · checking every 4 s")
                }
            }

            Column {
                SectionLabel("Recent commands")
                if (state.sendLog.isEmpty()) {
                    Text("Nothing sent yet.", color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.padding(start = 4.dp))
                } else {
                    ListGroup {
                        state.sendLog.take(15).forEachIndexed { i, entry ->
                            ListRow(
                                title = "${entry.targetName} · ${entry.commandName}",
                                subtitle = entry.error?.let { "${entry.timestamp} · $it" } ?: entry.timestamp,
                                subtitleColor = if (entry.status == SendStatus.FAILED) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurfaceVariant,
                                leading = {
                                    when (entry.status) {
                                        SendStatus.OK -> Icon(Icons.Filled.CheckCircle, contentDescription = "Sent", tint = MelodiousColors.Live, modifier = Modifier.size(20.dp))
                                        SendStatus.FAILED -> Icon(Icons.Outlined.ErrorOutline, contentDescription = "Failed", tint = MaterialTheme.colorScheme.error, modifier = Modifier.size(20.dp))
                                        SendStatus.PENDING -> Icon(Icons.Filled.Schedule, contentDescription = "Sending", tint = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.size(20.dp))
                                    }
                                },
                            )
                            if (i < minOf(state.sendLog.size, 15) - 1) GroupDivider()
                        }
                    }
                }
            }

            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                SectionLabel("IR sweep lab")
                Text(
                    "Sends every command a device has, one after another. Useful for finding which codes a device actually responds to.",
                    fontSize = 14.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    state.devices.forEach { d ->
                        FilterChip(selected = d.id == sweepDeviceId, onClick = { sweepDeviceId = d.id }, label = { Text(d.name) }, modifier = Modifier.heightIn(min = 40.dp))
                    }
                }
                Text("Gap between commands: ${sweepDelay.toInt()} ms", fontSize = 14.sp)
                Slider(value = sweepDelay, onValueChange = { sweepDelay = it }, valueRange = 40f..1000f)
                val sweepDevice = state.device(sweepDeviceId)
                if (state.activeBatchRunId != null) {
                    OutlinedButton(onClick = viewModel::cancelBatchSweep, modifier = Modifier.fillMaxWidth().height(52.dp)) {
                        CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
                        Spacer(Modifier.size(10.dp))
                        Text("Stop sweep")
                    }
                } else {
                    Button(
                        onClick = { sweepDevice?.let { viewModel.runBatchSweep(it.id, it.commands.map { c -> c.name }, sweepDelay.toInt()) } },
                        enabled = sweepDevice != null && sweepDevice.commands.isNotEmpty() && state.isConnected,
                        modifier = Modifier.fillMaxWidth().height(52.dp),
                    ) { Text("Send all ${sweepDevice?.commands?.size ?: 0} commands") }
                }
                state.batchSweepStatus?.let { Text(it, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant) }
            }

            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                SectionLabel("SSH recovery")
                Text(
                    "For when the web interface is locked or a hub service is stuck. Needs the hub's root SSH key. The key stays on this screen and is not saved.",
                    fontSize = 14.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                OutlinedTextField(
                    value = sshKey,
                    onValueChange = { sshKey = it },
                    label = { Text("Private key (PEM)") },
                    visualTransformation = PasswordVisualTransformation(),
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                    singleLine = true,
                )
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton(onClick = { viewModel.runSshInspectHub(sshKey) }, enabled = sshKey.isNotBlank() && !state.sshBusy) { Text("Check hub") }
                    OutlinedButton(onClick = { viewModel.runSshRestartServices(sshKey) }, enabled = sshKey.isNotBlank() && !state.sshBusy) { Text("Restart services") }
                    OutlinedButton(onClick = { confirmReset = true }, enabled = sshKey.isNotBlank() && !state.sshBusy) {
                        Text("Clear sign-in lock", color = if (sshKey.isNotBlank()) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
                if (state.sshConsoleOutput.isNotBlank()) {
                    SelectionContainer {
                        Text(
                            state.sshConsoleOutput,
                            fontFamily = FontFamily.Monospace,
                            fontSize = 12.sp,
                            lineHeight = 17.sp,
                            modifier = Modifier
                                .fillMaxWidth()
                                .clip(RoundedCornerShape(16.dp))
                                .background(MaterialTheme.colorScheme.surfaceContainerLowest)
                                .padding(14.dp),
                        )
                    }
                }
            }
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                SectionLabel("Logitech catalog")
                OutlinedTextField(
                    value = clientId,
                    onValueChange = { clientId = it },
                    label = { Text("OAuth client_id") },
                    placeholder = { Text(DEFAULT_CLIENT_ID) },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                Text(
                    "Leave empty to use Logitech's public desktop client_id ($DEFAULT_CLIENT_ID).",
                    fontSize = 14.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Button(
                    onClick = { viewModel.saveLogitechClientId(clientId) },
                    modifier = Modifier.fillMaxWidth().height(52.dp),
                ) { Text("Save client_id") }
            }
            Spacer(Modifier.height(16.dp))
        }
    }

    if (confirmReset) {
        ConfirmDialog(
            title = "Clear the sign-in lock?",
            text = "This removes the web interface password from the hub and restarts its services. Anyone on your network will be able to open the hub's web page until you set a new password.",
            confirmLabel = "Clear lock",
            destructive = true,
            onConfirm = { viewModel.runSshEmergencyResetAuth(sshKey) },
            onDismiss = { confirmReset = false },
        )
    }
}

@Composable
private fun StatusRow(label: String, value: String) {
    Row(
        Modifier.fillMaxWidth().heightIn(min = 52.dp).padding(horizontal = 16.dp, vertical = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(label, fontSize = 15.sp, modifier = Modifier.weight(1f))
        Text(value.ifBlank { "—" }, fontSize = 14.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, fontWeight = FontWeight.Normal, maxLines = 2)
    }
}
