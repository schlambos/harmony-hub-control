package app.melodious.ui.devices

import app.melodious.protocol.model.DeviceScreenRow
import app.melodious.protocol.model.ScreenIcons
import app.melodious.protocol.model.HaDeviceInfo
import app.melodious.protocol.model.HaState
import app.melodious.protocol.model.HomeControlDevice
import app.melodious.ui.components.HaStateStrip
import app.melodious.ui.components.ScreenIconPicker
import app.melodious.ui.components.ScreenIconTile
import androidx.compose.ui.draw.alpha
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.PowerSettingsNew
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.outlined.ContentPaste
import androidx.compose.material.icons.outlined.Lightbulb
import androidx.compose.material.icons.outlined.Menu
import androidx.compose.material.icons.outlined.Refresh
import androidx.compose.material.icons.outlined.Remove
import androidx.compose.material.icons.outlined.SettingsRemote
import androidx.compose.material.icons.outlined.Tune
import androidx.compose.material3.Button
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.melodious.MelodiousUiState
import app.melodious.MelodiousViewModel
import app.melodious.RemoteTarget
import app.melodious.ui.activities.CommandPicker
import app.melodious.ui.components.DetailPage
import app.melodious.ui.components.GroupDivider
import app.melodious.ui.components.IconTile
import app.melodious.ui.components.ListGroup
import app.melodious.ui.components.ScreenTitle
import app.melodious.ui.components.deviceIcon
import app.melodious.ui.components.rememberHaptics
import app.melodious.ui.remote.ButtonsSurface
import app.melodious.ui.remote.MoreKeysSheet
import app.melodious.ui.remote.rememberRemoteController
import app.melodious.ui.theme.MelodiousColors
import app.melodious.protocol.model.DeviceTouchScreen
import app.melodious.protocol.model.DeviceScreenKey
import app.melodious.protocol.model.DeviceTouchScreens
import app.melodious.protocol.model.HubDevice
import app.melodious.protocol.graph.SequenceStep

@Composable
fun DevicesTab(state: MelodiousUiState, viewModel: MelodiousViewModel, onOpenDevice: (String) -> Unit) {
    var query by rememberSaveable { mutableStateOf("") }
    var confirmRemoval by remember { mutableStateOf<HomeControlDevice?>(null) }
    val q = query.trim()
    val rows = state.devices.mapNotNull { device ->
        val nameHit = q.isEmpty() || device.name.contains(q, true) || device.model.contains(q, true) || device.manufacturer.contains(q, true)
        val commandHits = if (q.isEmpty()) 0 else device.commands.count { it.name.contains(q, true) }
        if (nameHit || commandHits > 0) Triple(device, nameHit, commandHits) else null
    }
    // The Logitech app's own smart-home devices (#352): they live in the hub's
    // AutomationConfig.json, so they are their own group with a Remove each.
    // Melodious's own Home Assistant devices are never here; the integration
    // manages those.
    val homeControl = state.homeControlDevices.orEmpty()
        .filter { q.isEmpty() || it.name.contains(q, true) || it.gatewayName.contains(q, true) }

    LaunchedEffect(state.activeEndpoint, state.isConnected) {
        if (state.isConnected) viewModel.refreshHomeControlDevices()
    }

    Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState())) {
        ScreenTitle("Devices")
        OutlinedTextField(
            value = query,
            onValueChange = { query = it },
            leadingIcon = { Icon(Icons.Filled.Search, contentDescription = null) },
            placeholder = { Text("Search devices or commands") },
            singleLine = true,
            shape = RoundedCornerShape(26.dp),
            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 12.dp),
        )
        if (rows.isEmpty()) {
            Text(
                if (q.isEmpty()) "No devices on this hub yet." else "Nothing matches “$q”.",
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
            )
        } else {
            ListGroup(Modifier.padding(horizontal = 16.dp)) {
                rows.forEachIndexed { i, (device, _, commandHits) ->
                    DeviceRow(
                        device = device,
                        subtitle = if (commandHits > 0) "$commandHits matching command${if (commandHits == 1) "" else "s"}"
                        else state.haStrip(device)?.summary
                            ?: listOf(device.model.ifBlank { device.manufacturer }, "${device.commands.size} commands").filter { it.isNotBlank() }.joinToString(" · "),
                        onClick = { onOpenDevice(device.id) },
                    )
                    if (i < rows.lastIndex) GroupDivider()
                }
            }
        }
        Text(
            "Open a device to control it directly, outside any activity. Each device also has Learn a button and Import codes.",
            fontSize = 13.sp,
            lineHeight = 19.sp,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.padding(horizontal = 20.dp, vertical = 16.dp),
        )
        if (homeControl.isNotEmpty()) {
            Text(
                HomeControlDevice.GROUP_LABEL,
                fontSize = 13.sp,
                fontWeight = FontWeight.Medium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
            )
            ListGroup(Modifier.padding(horizontal = 16.dp)) {
                homeControl.forEachIndexed { i, device ->
                    HomeControlRow(
                        device = device,
                        removing = state.homeControlRemoving,
                        onRemove = { confirmRemoval = device },
                        onRestore = { viewModel.restoreHomeControlDevice(device.id) },
                    )
                    if (i < homeControl.lastIndex) GroupDivider()
                }
            }
            Text(
                HomeControlDevice.groupNote(homeControl),
                fontSize = 13.sp,
                lineHeight = 19.sp,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 20.dp, vertical = 16.dp),
            )
        }
    }

    confirmRemoval?.let { device ->
        AlertDialog(
            onDismissRequest = { confirmRemoval = null },
            title = { Text("Remove ${device.name}?") },
            text = { Text(device.confirmText) },
            confirmButton = {
                TextButton(
                    enabled = !state.homeControlRemoving,
                    onClick = {
                        confirmRemoval = null
                        viewModel.removeHomeControlDevice(device.id)
                    },
                ) { Text("Remove") }
            },
            dismissButton = { TextButton(onClick = { confirmRemoval = null }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun HomeControlRow(
    device: HomeControlDevice,
    removing: Boolean,
    onRemove: () -> Unit,
    onRestore: () -> Unit = {},
) {
    Row(
        Modifier
            .fillMaxWidth()
            .heightIn(min = 72.dp)
            .padding(horizontal = 16.dp, vertical = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        Icon(Icons.Outlined.Lightbulb, contentDescription = null, modifier = Modifier.size(24.dp))
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(device.name, fontSize = 17.sp, fontWeight = FontWeight.Medium, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(device.subtitle, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        if (device.ignored) {
            TextButton(onClick = onRestore, enabled = !removing) { Text("Add back") }
        } else {
            TextButton(onClick = onRemove, enabled = !removing) { Text("Remove") }
        }
    }
}

@Composable
private fun DeviceRow(device: HubDevice, subtitle: String, onClick: () -> Unit) {
    Row(
        Modifier
            .fillMaxWidth()
            .clickable(onClickLabel = "Open ${device.name}", role = Role.Button, onClick = onClick)
            .heightIn(min = 72.dp)
            .padding(horizontal = 16.dp, vertical = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        IconTile(deviceIcon(device))
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(device.name, fontSize = 17.sp, fontWeight = FontWeight.Medium, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(subtitle, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        TransportBadge(device)
    }
}

internal fun transportBadgeLabel(device: HubDevice): String = when {
    device.isBleDevice -> "Bluetooth LE"
    device.isSwitch2Wake -> "BLE Wake"
    device.isWol -> "Wake on LAN"
    device.isBluetoothHid || device.isHubBluetooth -> "Bluetooth"
    device.isWebOsTv -> "LG webOS"
    device.isRokuTv -> "Roku"
    device.isSamsungTv -> "Samsung TV"
    device.isFireTv -> "Fire TV"
    device.isSonosSpeaker -> "Sonos"
    device.isSonyTv -> "Sony Bravia"
    device.isEnigma2Receiver -> "Enigma2"
    device.isDenonReceiver -> "Denon"
    device.isDenonHeos -> "HEOS"
    device.isXboxConsole -> "Xbox"
    device.isHomeAssistant -> "Home Assistant"
    device.isNetworkTv || device.isNetwork -> "Network"
    else -> "IR"
}

@Composable
private fun TransportBadge(device: HubDevice) {
    val bt = device.isBluetoothHid || device.isSwitch2Wake || device.isHubBluetooth || device.isBleDevice
    Text(
        transportBadgeLabel(device),
        fontSize = 12.sp,
        fontWeight = FontWeight.Medium,
        color = if (bt) Color(0xFFB9CBFF) else Color(0xFFC3C8D2),
        modifier = Modifier
            .clip(RoundedCornerShape(8.dp))
            .background(if (bt) MelodiousColors.RunningCard else MaterialTheme.colorScheme.surfaceContainerHighest)
            .padding(horizontal = 10.dp, vertical = 4.dp),
    )
}

// ============================================================================
// Device detail
// ============================================================================

private enum class DeviceTab { REMOTE, COMMANDS }

private enum class DeviceScreenConfirmation(val label: String) {
    RESET("Reset keys to default"), REMOVE("Remove remote screen"),
}

@Composable
fun DeviceDetailScreen(
    state: MelodiousUiState,
    viewModel: MelodiousViewModel,
    deviceId: String,
    onBack: () -> Unit,
    onOpenSettings: () -> Unit,
) {
    val device = state.device(deviceId)
    if (device == null) {
        DetailPage(title = "Device", onBack = onBack) { pad ->
            Text("This device is no longer on the hub.", modifier = Modifier.padding(pad).padding(20.dp))
        }
        return
    }
    val target = RemoteTarget.Device(device.id)
    val haptics = rememberHaptics(state.hapticsEnabled)
    val controller = rememberRemoteController(viewModel, target, state.keyMap(target), haptics)
    var tab by rememberSaveable { mutableStateOf(DeviceTab.REMOTE) }
    var showMoreKeys by rememberSaveable { mutableStateOf(false) }
    var showLearn by rememberSaveable { mutableStateOf(false) }
    var showImport by rememberSaveable { mutableStateOf(false) }
    var menuOpen by rememberSaveable { mutableStateOf(false) }
    // An offline hub can build a device screen without a template. Ask the radio only when
    // the maps don't tell us whether there's a screen remote.
    val screenFromMaps = state.deviceTouchScreen(device.id)
    val endpoint = state.activeEndpoint?.takeIf { state.isConnected }
    var pairedRemotes by remember(endpoint, device.id, screenFromMaps) { mutableStateOf(emptyList<String>()) }
    LaunchedEffect(endpoint, device.id, screenFromMaps) {
        if (endpoint != null && screenFromMaps == DeviceTouchScreen.NO_TOUCH) {
            pairedRemotes = viewModel.readPairedRemoteEquadIds(endpoint)
        }
    }
    val touchScreen = if (pairedRemotes.isEmpty()) screenFromMaps else state.deviceTouchScreen(device.id, pairedRemotes)
    val screenKeys = state.deviceScreenKeys(device.id)
    var showScreenKeys by remember(endpoint, device.id) { mutableStateOf(false) }
    var showScreenRows by remember(endpoint, device.id) { mutableStateOf(false) }
    var confirmKeyAction by remember(endpoint, device.id) { mutableStateOf<DeviceScreenConfirmation?>(null) }

    DisposableEffect(device.id) {
        viewModel.visibleRemoteTarget = target
        onDispose {
            if (viewModel.visibleRemoteTarget == target) viewModel.visibleRemoteTarget = null
            viewModel.stopHold()
        }
    }

    DetailPage(
        title = device.name,
        onBack = onBack,
        actions = {
            IconButton(onClick = onOpenSettings) {
                Icon(Icons.Outlined.Tune, contentDescription = "${device.name} settings")
            }
            IconButton(onClick = { haptics.longPress(); viewModel.powerOffDevice(device.id) }) {
                Icon(Icons.Filled.PowerSettingsNew, contentDescription = "Power ${device.name}", tint = MelodiousColors.OnPowerContainer)
            }
            if (touchScreen == DeviceTouchScreen.NONE || touchScreen == DeviceTouchScreen.MADE) {
                Box {
                    IconButton(onClick = { menuOpen = true }, enabled = !state.deviceScreenSaving) {
                        Icon(Icons.Filled.MoreVert, contentDescription = "More options for ${device.name}")
                    }
                    DropdownMenu(expanded = menuOpen, onDismissRequest = { menuOpen = false }) {
                        DropdownMenuItem(
                            text = { Text(if (touchScreen == DeviceTouchScreen.MADE) "Rebuild remote screen" else "Make remote screen") },
                            leadingIcon = {
                                Icon(
                                    if (touchScreen == DeviceTouchScreen.MADE) Icons.Outlined.Refresh else Icons.Outlined.SettingsRemote,
                                    contentDescription = null,
                                )
                            },
                            onClick = { menuOpen = false; viewModel.saveDeviceScreen(device.id, remove = false) },
                        )
                        if (touchScreen == DeviceTouchScreen.MADE) {
                            DropdownMenuItem(
                                text = { Text("Remote screen rows") },
                                leadingIcon = { Icon(Icons.Outlined.Menu, contentDescription = null) },
                                onClick = { menuOpen = false; showScreenRows = true },
                            )
                            if (!device.isHomeAssistant) {
                                DropdownMenuItem(
                                    text = { Text("Remote screen keys") },
                                    leadingIcon = { Icon(Icons.Outlined.SettingsRemote, contentDescription = null) },
                                    onClick = { menuOpen = false; showScreenKeys = true },
                                )
                                DropdownMenuItem(
                                    text = { Text(DeviceScreenConfirmation.RESET.label) },
                                    leadingIcon = { Icon(Icons.Outlined.Refresh, contentDescription = null) },
                                    onClick = { menuOpen = false; confirmKeyAction = DeviceScreenConfirmation.RESET },
                                )
                            }
                            DropdownMenuItem(
                                text = { Text(DeviceScreenConfirmation.REMOVE.label) },
                                leadingIcon = { Icon(Icons.Outlined.Remove, contentDescription = null) },
                                onClick = {
                                    menuOpen = false
                                    if (screenKeys.any { it.overridden }) confirmKeyAction = DeviceScreenConfirmation.REMOVE
                                    else viewModel.saveDeviceScreen(device.id, remove = true)
                                },
                            )
                        }
                    }
                }
            }
        },
    ) { pad ->
        Column(Modifier.padding(pad).fillMaxSize()) {
            Row(
                Modifier
                    .padding(horizontal = 16.dp, vertical = 4.dp)
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(50))
                    .background(MelodiousColors.Card)
                    .padding(4.dp),
                horizontalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                DeviceTab.entries.forEach { t ->
                    val sel = t == tab
                    Box(
                        Modifier
                            .weight(1f)
                            .height(40.dp)
                            .clip(RoundedCornerShape(50))
                            .background(if (sel) MaterialTheme.colorScheme.primaryContainer else MelodiousColors.Card)
                            .clickable(role = Role.Tab) { tab = t },
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(
                            if (t == DeviceTab.REMOTE) "Remote" else "Commands (${device.commands.size})",
                            fontSize = 14.sp,
                            fontWeight = FontWeight.Medium,
                            color = if (sel) MaterialTheme.colorScheme.onPrimaryContainer else MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
            }
            state.haStrip(device)?.let { info ->
                HaStateStrip(listOf(device to info), Modifier.padding(horizontal = 16.dp, vertical = 6.dp), single = true)
            }
            when (tab) {
                DeviceTab.REMOTE -> ButtonsSurface(controller, onMoreKeys = { showMoreKeys = true }, Modifier.weight(1f))
                DeviceTab.COMMANDS -> CommandsList(
                    device = device,
                    haInfo = state.haInfo(device),
                    onSend = { haptics.tap(); viewModel.sendDeviceCommand(device.id, it) },
                    onLearn = { showLearn = true },
                    onImport = { showImport = true },
                    modifier = Modifier.weight(1f),
                )
            }
        }
    }

    if (showMoreKeys) {
        MoreKeysSheet(
            title = device.name,
            controller = controller,
            devices = listOf(device),
            onSendDeviceCommand = viewModel::sendDeviceCommand,
            onDismiss = { showMoreKeys = false },
        )
    }
    if (showLearn) LearnSheet(state, viewModel, device, onDismiss = { showLearn = false; viewModel.clearIrCapture() })
    if (showImport) ImportSheet(state, viewModel, device, onDismiss = { showImport = false })

    if (showScreenKeys && touchScreen == DeviceTouchScreen.MADE && !device.isHomeAssistant) {
        DeviceScreenKeysSheet(
            device = device,
            keys = screenKeys,
            saving = state.deviceScreenSaving,
            onDismiss = { showScreenKeys = false },
            onSave = { changes, onError ->
                viewModel.saveDeviceKeys(device.id, changes, onSaved = { showScreenKeys = false }, onError = onError)
            },
        )
    }
    if (showScreenRows && touchScreen == DeviceTouchScreen.MADE) {
        DeviceScreenRowsSheet(
            device = device,
            rows = state.deviceScreenRows(device.id),
            saving = state.deviceScreenSaving,
            onDismiss = { showScreenRows = false },
            onSave = { rows, onError ->
                viewModel.saveDeviceScreenRows(device.id, rows, onSaved = { showScreenRows = false }, onError = onError)
            },
        )
    }
    confirmKeyAction?.let { action ->
        AlertDialog(
            onDismissRequest = { confirmKeyAction = null },
            title = { Text("${action.label}?") },
            text = { Text("This removes your key choices for ${device.name}.") },
            confirmButton = {
                TextButton(onClick = {
                    confirmKeyAction = null
                    when (action) {
                        DeviceScreenConfirmation.REMOVE -> viewModel.saveDeviceScreen(device.id, remove = true)
                        DeviceScreenConfirmation.RESET -> viewModel.saveDeviceKeys(device.id, reset = true)
                    }
                }) { Text(action.label) }
            },
            dismissButton = { TextButton(onClick = { confirmKeyAction = null }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun CommandsList(
    device: HubDevice,
    haInfo: HaDeviceInfo?,
    onSend: (String) -> Unit,
    onLearn: () -> Unit,
    onImport: () -> Unit,
    modifier: Modifier = Modifier,
) {
    var query by rememberSaveable { mutableStateOf("") }
    val commands = device.commands.filter { query.isBlank() || it.name.contains(query.trim(), true) }
    LazyColumn(modifier.fillMaxWidth(), contentPadding = PaddingValues(bottom = 24.dp)) {
        item {
            if (device.isBleDevice) {
                Text(
                    "Bluetooth LE device on the hub's USB dongle (hci1) — keys go out as BLE HID, or as GATT writes for a custom peripheral. Pair or remove it under Settings › Bluetooth keyboard. The built-in Bluetooth (hci0) is not used for this device.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else if (device.isWol) {
                Text(
                    "Wake on LAN target — tap Wake to wake this device over your network. There is no Off (the device sleeps on its own). Add or edit Wake on LAN targets from the Web or Desktop app.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else if (device.isSwitch2Wake) {
                Text(
                    "Nintendo Switch 2 wake device — tap Wake to send the 2-second Bluetooth wake burst. Power Off is a no-op (sleep is handled by TV HDMI-CEC standby or the console itself).",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else if (device.isSamsungTv) {
                Text(
                    "Samsung TV — commands run directly over your LAN (Power On uses Wake-on-LAN when a MAC is configured). Add or re-pair Samsung TVs from the Web or Desktop app.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else if (device.isXboxConsole) {
                Text(
                    "Xbox — Power On and awake/asleep status run directly over your LAN (the console's power mode must be Sleep). There is no network Power Off: add the Xbox from the catalog as well and use its IR commands for turning off and everything else. Add or remove network Xboxes from the Web or Desktop app.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else if (device.isWebOsTv) {
                Text(
                    "LG webOS TV — commands run directly over your LAN (Power On uses Wake-on-LAN when a MAC is configured). Add or re-pair LG webOS TVs from the Web or Desktop app. Experimental: known to have problems on some newer LG TVs.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else if (device.isSonosSpeaker) {
                Text(
                    "Sonos speaker — commands run directly over your LAN, including one command per Sonos Favourite. To start music with an activity, add Play or a Favourite as a start step. Add speakers from the Web or Desktop app. Grouped speakers: transport goes to the group coordinator, volume stays on this speaker.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else if (device.isEnigma2Receiver) {
                Text(
                    "Enigma2 receiver — commands run directly over your LAN through the receiver's OpenWebif web interface (nothing is installed on the receiver). Add or re-test receivers from the Web or Desktop app.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else if (device.isRokuTv) {
                Text(
                    "Roku — commands run directly over your LAN, including one command per installed app (Power On wakes a Roku TV over the network when needed). Add Rokus from the Web or Desktop app; on the Roku, \"Control by mobile apps\" must be on (Settings > System > Advanced system settings).",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else if (device.isHomeAssistant) {
                Text(
                    "Commands for this device come from Home Assistant. Rename them there.",
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 12.dp),
                )
            } else {
                Row(Modifier.padding(horizontal = 16.dp, vertical = 12.dp), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    OutlinedButton(onClick = onLearn, modifier = Modifier.weight(1f).height(48.dp)) {
                        Icon(Icons.Outlined.SettingsRemote, contentDescription = null, modifier = Modifier.size(18.dp))
                        Spacer(Modifier.size(8.dp))
                        Text("Learn a button")
                    }
                    OutlinedButton(onClick = onImport, modifier = Modifier.weight(1f).height(48.dp)) {
                        Icon(Icons.Outlined.ContentPaste, contentDescription = null, modifier = Modifier.size(18.dp))
                        Spacer(Modifier.size(8.dp))
                        Text("Import codes")
                    }
                }
            }
            OutlinedTextField(
                value = query,
                onValueChange = { query = it },
                leadingIcon = { Icon(Icons.Filled.Search, contentDescription = null) },
                placeholder = { Text("Search ${device.commands.size} commands") },
                singleLine = true,
                shape = RoundedCornerShape(26.dp),
                modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp).padding(bottom = 8.dp),
            )
            Text(
                "Tap a command to send it.",
                fontSize = 13.sp,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 20.dp, vertical = 4.dp),
            )
        }
        items(commands, key = { it.name }) { cmd ->
            // Dimmed, still sendable: Home Assistant says it would change nothing right now.
            val redundant = HaState.isCommandRedundant(cmd.name, haInfo)
            Column(Modifier.alpha(if (redundant) 0.55f else 1f)) {
                Row(
                    Modifier
                        .fillMaxWidth()
                        .clickable(onClickLabel = "Send ${cmd.name}", role = Role.Button) { onSend(cmd.name) }
                        .heightIn(min = 52.dp)
                        .padding(horizontal = 20.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Text(cmd.name, fontSize = 16.sp, modifier = Modifier.weight(1f))
                    if (cmd.isLearned) Text("Learned", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                HorizontalDivider(Modifier.padding(start = 20.dp), color = MelodiousColors.Divider)
            }
        }
    }

}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun DeviceScreenKeysSheet(
    device: HubDevice,
    keys: List<DeviceScreenKey>,
    saving: Boolean,
    onDismiss: () -> Unit,
    onSave: (Map<String, String?>, (String) -> Unit) -> Unit,
) {
    var changes by remember { mutableStateOf(emptyMap<String, String?>()) }
    var editingKey by remember { mutableStateOf<String?>(null) }
    var saveError by remember { mutableStateOf<String?>(null) }
    val listState = rememberLazyListState()
    val row = keys.firstOrNull { it.key == editingKey }
    fun current(key: DeviceScreenKey) = if (changes.containsKey(key.key)) changes[key.key] else key.command

    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
    ) {
        Column(Modifier.fillMaxHeight(0.8f).padding(horizontal = 20.dp).imePadding()) {
            if (row == null) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("Remote screen keys", style = MaterialTheme.typography.titleLarge, modifier = Modifier.weight(1f))
                    Button(enabled = !saving, onClick = {
                        saveError = null
                        if (changes.isEmpty()) onDismiss() else onSave(changes) { saveError = it }
                    }) { Text("Done") }
                }
                Text(DeviceTouchScreens.SYNC_NOTE, color = MaterialTheme.colorScheme.onSurfaceVariant)
                if (saving) LinearProgressIndicator(Modifier.fillMaxWidth())
                saveError?.let { Text(it, color = MaterialTheme.colorScheme.error) }
                LazyColumn(state = listState, contentPadding = PaddingValues(vertical = 8.dp)) {
                    items(keys, key = { it.key }) { key ->
                        ListItem(
                            headlineContent = { Text(key.label) },
                            supportingContent = { Text(current(key) ?: "Unassigned") },
                            modifier = Modifier.clickable(enabled = !saving, role = Role.Button) { editingKey = key.key },
                        )
                        HorizontalDivider(color = MelodiousColors.Divider)
                    }
                }
            } else {
                var choice by remember(row.key) { mutableStateOf(current(row)) }
                var touched by remember(row.key) { mutableStateOf(false) }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("${row.label} button", style = MaterialTheme.typography.titleLarge, modifier = Modifier.weight(1f))
                    TextButton(onClick = { choice = null; touched = true }) { Text("Clear") }
                    Button(onClick = {
                        if (touched) changes = changes + (row.key to choice)
                        editingKey = null
                    }) { Text("Done") }
                }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("Now: ${choice ?: "Unassigned"}", modifier = Modifier.weight(1f))
                    TextButton(onClick = { editingKey = null }) { Text("Cancel") }
                }
                CommandPicker(
                    devices = listOf(device),
                    selected = choice?.let { SequenceStep.Command(device.id, it) },
                    modifier = Modifier.weight(1f),
                    onPick = { choice = it.command; touched = true },
                )
            }
        }
    }
}

/**
 * The rows of a device's screen (#310): name, icon, place and hidden. Saves through
 * /api/device-screen, which rebuilds the screen from the device's commands and applies the edits,
 * so a Home Assistant push or a rebuild keeps them.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun DeviceScreenRowsSheet(
    device: HubDevice,
    rows: List<DeviceScreenRow>,
    saving: Boolean,
    onDismiss: () -> Unit,
    onSave: (List<DeviceScreenRow>, (String) -> Unit) -> Unit,
) {
    var draft by remember(rows) { mutableStateOf(rows) }
    var editing by remember { mutableStateOf(-1) }
    var pickingIcon by remember { mutableStateOf(false) }
    var saveError by remember { mutableStateOf<String?>(null) }
    val row = draft.getOrNull(editing)

    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
    ) {
        Column(Modifier.fillMaxHeight(0.9f).padding(horizontal = 20.dp).imePadding()) {
            if (row == null) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("Remote screen rows", style = MaterialTheme.typography.titleLarge, modifier = Modifier.weight(1f))
                    Button(enabled = !saving, onClick = {
                        saveError = null
                        val problem = draft.firstNotNullOfOrNull(::rowProblem)
                        if (problem != null) saveError = problem
                        else onSave(draft) { saveError = it }
                    }) { Text("Done") }
                }
                Text(DeviceTouchScreens.SYNC_NOTE, color = MaterialTheme.colorScheme.onSurfaceVariant)
                if (saving) LinearProgressIndicator(Modifier.fillMaxWidth())
                saveError?.let { Text(it, color = MaterialTheme.colorScheme.error) }
                LazyColumn(contentPadding = PaddingValues(vertical = 8.dp)) {
                    itemsIndexed(draft, key = { _, item -> item.commandName }) { index, item ->
                        ListItem(
                            leadingContent = { ScreenIconTile(item.functionId) },
                            headlineContent = { Text(item.text) },
                            supportingContent = { Text(if (item.hidden) "${item.commandName} · hidden" else item.commandName) },
                            trailingContent = {
                                Row {
                                    IconButton(
                                        onClick = { draft = draft.moved(index, -1) },
                                        enabled = !saving && !item.hidden && index > 0,
                                    ) { Icon(Icons.Filled.KeyboardArrowUp, contentDescription = "Move ${item.text} up") }
                                    IconButton(
                                        onClick = { draft = draft.moved(index, 1) },
                                        enabled = !saving && !item.hidden && index < draft.lastIndex,
                                    ) { Icon(Icons.Filled.KeyboardArrowDown, contentDescription = "Move ${item.text} down") }
                                }
                            },
                            modifier = Modifier.clickable(enabled = !saving, role = Role.Button) { editing = index },
                        )
                        HorizontalDivider(color = MelodiousColors.Divider)
                    }
                }
            } else {
                var name by remember(editing) { mutableStateOf(row.text) }
                var hidden by remember(editing) { mutableStateOf(row.hidden) }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("Edit row", style = MaterialTheme.typography.titleLarge, modifier = Modifier.weight(1f))
                    Button(onClick = {
                        val next = row.copy(text = name.replace(Regex("\\s+"), " ").trim(), hidden = hidden)
                        val problem = rowProblem(next)
                        if (problem != null) saveError = problem
                        else {
                            saveError = null
                            draft = draft.toMutableList().also { it[editing] = next }
                            editing = -1
                        }
                    }) { Text("Done") }
                }
                saveError?.let { Text(it, color = MaterialTheme.colorScheme.error) }
                OutlinedTextField(
                    value = name,
                    onValueChange = { name = it.take(64) },
                    label = { Text("Name on the remote") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                Row(verticalAlignment = Alignment.CenterVertically) {
                    ScreenIconTile(row.functionId)
                    Spacer(Modifier.size(12.dp))
                    Text(ScreenIcons.byId(row.functionId)?.let { "${it.name} (${it.id})" } ?: "No icon", modifier = Modifier.weight(1f))
                    OutlinedButton(onClick = { pickingIcon = true }) { Text("Change icon") }
                }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        Text("Keep this row off the screen")
                        Text("A hidden row comes back when you show it again.", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    Switch(checked = hidden, onCheckedChange = { hidden = it })
                }
                Text("Sends ${row.commandName}.", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                TextButton(onClick = { editing = -1; saveError = null }) { Text("Back") }
            }
        }
    }
    if (pickingIcon && row != null) {
        ScreenIconPicker(
            current = row.functionId,
            onPick = { picked ->
                draft = draft.toMutableList().also { it[editing] = row.copy(functionId = picked) }
                pickingIcon = false
            },
            onDismiss = { pickingIcon = false },
        )
    }
}

/** What the hub would refuse about a row, or null when it is fine. */
private fun rowProblem(row: DeviceScreenRow): String? = when {
    row.text.isBlank() -> "${row.commandName} needs a name."
    row.text.length > 64 -> "“${row.commandName}” is longer than 64 characters."
    row.text.any { it.code < 0x20 || it.code == 0x7f } -> "“${row.commandName}” has a character the remote can't show."
    else -> null
}

private fun List<DeviceScreenRow>.moved(index: Int, step: Int): List<DeviceScreenRow> {
    val to = index + step
    if (to < 0 || to > lastIndex) return this
    return toMutableList().also {
        val moved = it.removeAt(index)
        it.add(to, moved)
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun LearnSheet(state: MelodiousUiState, viewModel: MelodiousViewModel, device: HubDevice, onDismiss: () -> Unit) {
    var name by rememberSaveable { mutableStateOf("") }
    val capture = state.lastIrCapture?.takeIf { !it.empty }
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
    ) {
        Column(
            Modifier.padding(horizontal = 20.dp).padding(bottom = 24.dp).navigationBarsPadding().imePadding(),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Text("Learn a button", fontSize = 20.sp, fontWeight = FontWeight.Medium)
            when {
                state.irCapturing -> {
                    Text("Listening… Point your original ${device.name} remote at the hub and press the button once.", fontSize = 15.sp)
                    LinearProgressIndicator(Modifier.fillMaxWidth())
                }
                capture == null -> {
                    Text(
                        "Point your original ${device.name} remote at the front of the hub, then tap Start and press the button you want to copy.",
                        fontSize = 15.sp,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    Button(onClick = { viewModel.captureIrFromRemote() }, modifier = Modifier.fillMaxWidth().height(52.dp)) {
                        Text("Start listening")
                    }
                }
                else -> {
                    Text("Got it. ${capture.analysis.ifBlank { capture.mode.uppercase() + " signal" }}", fontSize = 15.sp, color = MelodiousColors.Live)
                    OutlinedTextField(
                        value = name,
                        onValueChange = { name = it },
                        label = { Text("Command name (e.g. InputHdmi3)") },
                        singleLine = true,
                        shape = RoundedCornerShape(16.dp),
                        modifier = Modifier.fillMaxWidth(),
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        OutlinedButton(onClick = { viewModel.testLearnedCommand(device.id, name) }, modifier = Modifier.weight(1f).height(52.dp)) {
                            Text("Test")
                        }
                        Button(
                            onClick = { viewModel.saveLearnedCommand(device.id, name) },
                            enabled = name.isNotBlank() && !state.irBusy,
                            modifier = Modifier.weight(2f).height(52.dp),
                        ) {
                            if (state.irBusy) CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp) else Text("Save to ${device.name}")
                        }
                    }
                    androidx.compose.material3.TextButton(onClick = { viewModel.captureIrFromRemote() }) { Text("Learn again") }
                }
            }
        }
    }
}

private enum class ImportTab { CATALOG, PASTE }

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun ImportSheet(state: MelodiousUiState, viewModel: MelodiousViewModel, device: HubDevice, onDismiss: () -> Unit) {
    var tab by rememberSaveable { mutableStateOf(ImportTab.CATALOG) }
    androidx.compose.runtime.LaunchedEffect(device.id) { viewModel.openCatalogTab(device.id) }
    androidx.compose.runtime.DisposableEffect(device.id) {
        onDispose { viewModel.closeCatalogTab() }
    }
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
    ) {
        Column(
            Modifier
                .padding(horizontal = 20.dp)
                .padding(bottom = 24.dp)
                .navigationBarsPadding()
                .imePadding()
                .verticalScroll(rememberScrollState()),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Text("Import codes", fontSize = 20.sp, fontWeight = FontWeight.Medium)
            // Tab row, in the web sheet's order; the sheet opens on the first tab.
            Row(
                Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(50))
                    .background(MelodiousColors.Card)
                    .padding(4.dp),
                horizontalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                ImportTab.entries.forEach { t ->
                    val sel = t == tab
                    Box(
                        Modifier
                            .weight(1f)
                            .height(40.dp)
                            .clip(RoundedCornerShape(50))
                            .background(if (sel) MaterialTheme.colorScheme.primaryContainer else MelodiousColors.Card)
                            .clickable(role = Role.Tab) { tab = t },
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(
                            if (t == ImportTab.CATALOG) "Logitech catalog" else "Paste",
                            fontSize = 14.sp,
                            fontWeight = FontWeight.Medium,
                            color = if (sel) MaterialTheme.colorScheme.onPrimaryContainer else MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
            }
            when (tab) {
                ImportTab.CATALOG -> CatalogImportTab(state, viewModel, device, onImported = onDismiss)
                ImportTab.PASTE -> PasteImportTab(state, viewModel, device, onDismiss)
            }
        }
    }
}

@Composable
private fun PasteImportTab(state: MelodiousUiState, viewModel: MelodiousViewModel, device: HubDevice, onDismiss: () -> Unit) {
    var text by rememberSaveable { mutableStateOf("") }
    Column(verticalArrangement = Arrangement.spacedBy(14.dp)) {
        Text(
            "Paste codes from IRDB (CSV), name|mode|code lines, or a Pronto hex code. They'll be added to ${device.name}.",
            fontSize = 14.sp,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        OutlinedTextField(
            value = text,
            onValueChange = { text = it },
            placeholder = { Text("Paste here") },
            textStyle = MaterialTheme.typography.bodyMedium.copy(fontFamily = FontFamily.Monospace),
            shape = RoundedCornerShape(16.dp),
            modifier = Modifier.fillMaxWidth().heightIn(min = 160.dp, max = 280.dp),
        )
        Button(
            onClick = { if (viewModel.importIrPayload(device.id, text)) onDismiss() },
            enabled = text.isNotBlank() && !state.irBusy,
            modifier = Modifier.fillMaxWidth().height(52.dp),
        ) {
            Text("Import")
        }
    }
}
