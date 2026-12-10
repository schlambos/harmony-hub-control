package app.melodious.ui.settings

import android.content.Intent
import android.net.Uri
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ExpandMore
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.Router
import androidx.compose.material.icons.filled.Wifi
import androidx.compose.material.icons.outlined.ErrorOutline
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.melodious.MelodiousUiState
import app.melodious.MelodiousViewModel
import app.melodious.HubConnection
import app.melodious.protocol.model.HubNames
import app.melodious.protocol.model.isSameHubAs
import app.melodious.system.SavedHub
import app.melodious.ui.components.ConfirmDialog
import app.melodious.ui.components.DetailPage
import app.melodious.ui.components.GroupDivider
import app.melodious.ui.components.IconTile
import app.melodious.ui.components.ListGroup
import app.melodious.ui.components.ListRow
import app.melodious.ui.components.SectionLabel
import app.melodious.ui.components.StatusDot
import app.melodious.ui.theme.MelodiousColors

/** Full-screen first-run / lost-connection page. */
@Composable
fun ConnectGate(state: MelodiousUiState, viewModel: MelodiousViewModel) {
    Column(Modifier.fillMaxSize().imePadding().verticalScroll(rememberScrollState())) {
        Column(Modifier.padding(start = 20.dp, end = 20.dp, top = 32.dp, bottom = 8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            IconTile(Icons.Filled.Router, size = 56, container = MaterialTheme.colorScheme.primaryContainer, tint = MaterialTheme.colorScheme.onPrimaryContainer)
            Spacer(Modifier.height(8.dp))
            Text(
                when (state.connection) {
                    HubConnection.SEARCHING -> "Looking for your hub…"
                    HubConnection.CONNECTING -> "Connecting…"
                    HubConnection.UNREACHABLE -> "Can't reach your hub"
                    HubConnection.NOT_FOUND -> "No hub found"
                    HubConnection.CONNECTED -> "Connected"
                },
                fontSize = 28.sp,
                fontWeight = FontWeight.Medium,
            )
            Text(
                when (state.connection) {
                    HubConnection.UNREACHABLE -> "Make sure your phone is on the same Wi-Fi as the hub and the hub is powered on."
                    HubConnection.NOT_FOUND -> "Your network may block discovery. Enter the hub's IP address below."
                    else -> "Make sure your phone is on the same Wi-Fi as the hub."
                },
                fontSize = 15.sp,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
        HubConnectContent(state, viewModel, showRetry = true)
    }
}

/** Settings › Hub. */
@Composable
fun HubSettingsScreen(state: MelodiousUiState, viewModel: MelodiousViewModel, onBack: () -> Unit) {
    DetailPage(title = "Hub", onBack = onBack) { pad ->
        Column(Modifier.padding(pad).fillMaxSize().imePadding().verticalScroll(rememberScrollState())) {
            HubConnectContent(state, viewModel, showRetry = false)
        }
    }
}

@Composable
private fun HubConnectContent(state: MelodiousUiState, viewModel: MelodiousViewModel, showRetry: Boolean) {
    val context = LocalContext.current
    val saved = state.activeEndpoint
    var host by rememberSaveable { mutableStateOf(saved?.host.orEmpty()) }
    var port by rememberSaveable { mutableStateOf((saved?.webUiPort ?: 8080).toString()) }
    var showSignIn by rememberSaveable { mutableStateOf(saved?.basicAuthHeader != null) }
    var user by rememberSaveable { mutableStateOf("") }
    var password by rememberSaveable { mutableStateOf("") }
    val busy = state.connection == HubConnection.CONNECTING || state.connection == HubConnection.SEARCHING

    Column(Modifier.padding(horizontal = 16.dp, vertical = 16.dp), verticalArrangement = Arrangement.spacedBy(20.dp)) {
        if (state.connection == HubConnection.UNREACHABLE && state.connectionError != null) {
            Row(
                Modifier.fillMaxWidth().clip(RoundedCornerShape(20.dp)).background(MelodiousColors.PowerContainer).padding(16.dp),
                horizontalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Icon(Icons.Outlined.ErrorOutline, contentDescription = null, tint = MelodiousColors.OnPowerContainer)
                Text(
                    "${saved?.host ?: "Hub"}: ${state.connectionError}",
                    color = MelodiousColors.OnPowerContainer,
                    fontSize = 14.sp,
                    modifier = Modifier.weight(1f),
                )
            }
        }
        if (showRetry && saved != null && !busy) {
            Button(onClick = viewModel::retryConnection, modifier = Modifier.fillMaxWidth().height(52.dp)) {
                Text("Try again", fontSize = 15.sp)
            }
        }

        if (state.savedHubs.isNotEmpty()) {
            YourHubsSection(state, viewModel, busy)
        }

        HubSwitchDialogs(state, viewModel)

        Column {
            Row(verticalAlignment = Alignment.CenterVertically) {
                SectionLabel("Hubs on this network", Modifier.weight(1f))
                if (state.isScanningHubs) {
                    CircularProgressIndicator(Modifier.size(18.dp).padding(end = 4.dp), strokeWidth = 2.dp)
                    Spacer(Modifier.width(8.dp))
                } else {
                    TextButton(onClick = viewModel::scanForHubs) { Text("Search again") }
                }
            }
            // Remembered hubs live in Your hubs above; here only hubs never seen before.
            val newHubs = state.discoveredHubs.filter { found ->
                state.savedHubs.none { it.endpoint.isSameHubAs(found) }
            }
            if (newHubs.isEmpty()) {
                Text(
                    if (state.isScanningHubs) "Searching…" else "None found.",
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(start = 4.dp),
                )
            } else {
                ListGroup {
                    newHubs.forEachIndexed { i, hub ->
                        val isActive = state.isConnected && saved?.isSameHubAs(hub) == true
                        ListRow(
                            title = hub.name.ifBlank { "Hub" },
                            subtitle = hub.host + if (hub.webUiPort != 8080) ":${hub.webUiPort}" else "",
                            leading = { IconTile(Icons.Filled.Router, size = 40) },
                            trailing = {
                                if (isActive) {
                                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                        StatusDot(MelodiousColors.Live)
                                        Text("Connected", fontSize = 13.sp, color = MelodiousColors.Live)
                                    }
                                }
                            },
                            enabled = !busy,
                            onClick = { viewModel.connectToHub(hub) },
                        )
                        if (i < newHubs.lastIndex) GroupDivider()
                    }
                }
            }
        }

        Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
            SectionLabel("Enter address")
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                OutlinedTextField(
                    value = host,
                    onValueChange = { host = it.trim() },
                    label = { Text("Hub IP address") },
                    placeholder = { Text("192.168.1.20") },
                    singleLine = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.weight(1f),
                )
                OutlinedTextField(
                    value = port,
                    onValueChange = { port = it.filter(Char::isDigit).take(5) },
                    label = { Text("Port") },
                    singleLine = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.width(100.dp),
                )
            }
            if (showSignIn) {
                OutlinedTextField(
                    value = user,
                    onValueChange = { user = it },
                    label = { Text("Username") },
                    singleLine = true,
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = password,
                    onValueChange = { password = it },
                    label = { Text("Password") },
                    singleLine = true,
                    visualTransformation = PasswordVisualTransformation(),
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password),
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
            } else {
                TextButton(onClick = { showSignIn = true }) { Text("My hub needs a sign-in") }
            }
            OutlinedButton(
                onClick = { viewModel.connectManualHub(host, port.toIntOrNull() ?: 8080, user, password) },
                enabled = host.isNotBlank() && !busy,
                modifier = Modifier.fillMaxWidth().height(52.dp),
            ) {
                if (state.connection == HubConnection.CONNECTING) {
                    CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
                    Spacer(Modifier.width(10.dp))
                }
                Text("Connect")
            }
        }

        /* The hub's own Wi-Fi settings (the same web UI flow on every
         * platform): WPA2 everywhere, plus WPA2/WPA3 transition and
         * WPA3-only where the hub feature-detects its newer kernel. There
         * is deliberately no native Wi-Fi serializer here, so Android can
         * never write a profile the running hub cannot parse. */
        if (saved != null) {
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                SectionLabel("Hub Wi-Fi")
                ListGroup {
                    ListRow(
                        title = "Wi-Fi settings",
                        subtitle = "Open the hub's Wi-Fi page (WPA2 / transition / WPA3-only where supported)",
                        leading = { IconTile(Icons.Filled.Wifi, size = 40) },
                        onClick = {
                            val host = if (saved.host.contains(':') && !saved.host.startsWith('[')) {
                                "[${saved.host}]"
                            } else {
                                saved.host
                            }
                            val url = "http://$host:${saved.webUiPort}/#wifi"
                            context.startActivity(
                                Intent(Intent.ACTION_VIEW, Uri.parse(url))
                                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
                            )
                        },
                    )
                }
            }
        }
        Spacer(Modifier.height(16.dp))
    }
}

/** A remembered hub answers on its address, or it is the connected one. */
internal fun hubOnline(state: MelodiousUiState, hub: SavedHub): Boolean {
    if (state.discoveredHubs.any { hub.endpoint.isSameHubAs(it) }) return true
    return hub.id == state.activeHubId && state.isConnected
}

private fun hubAddress(hub: SavedHub): String =
    hub.host + if (hub.port != 8080) ":${hub.port}" else ""

/** Remembered hubs, above the network list. One tap switches. */
@Composable
private fun YourHubsSection(state: MelodiousUiState, viewModel: MelodiousViewModel, busy: Boolean) {
    var renaming by remember { mutableStateOf<SavedHub?>(null) }
    var removing by remember { mutableStateOf<SavedHub?>(null) }
    Column {
        SectionLabel("Your hubs")
        ListGroup {
            state.savedHubs.forEachIndexed { i, hub ->
                SavedHubRow(
                    state = state,
                    hub = hub,
                    busy = busy,
                    onSwitch = { viewModel.requestSwitchHub(hub.id) },
                    onRename = { renaming = hub },
                    onRemove = { removing = hub },
                )
                if (i < state.savedHubs.lastIndex) GroupDivider()
            }
        }
    }
    renaming?.let { hub ->
        HubRenameDialog(
            currentName = hub.name,
            otherNames = state.savedHubs.filter { it.id != hub.id }.map { it.name },
            onDismiss = { renaming = null },
            onSave = { name -> viewModel.renameHub(hub.id, name) },
        )
    }
    removing?.let { hub ->
        val dirty = state.touchDraftDirty || state.wizardOpen
        ConfirmDialog(
            title = "Remove ${hub.name}?",
            text = "This removes the hub from this phone. Its saved sign-in is removed too." +
                if (dirty) " Unsaved changes will be discarded." else "",
            confirmLabel = "Remove",
            onConfirm = { viewModel.removeHub(hub.id) },
            onDismiss = { removing = null },
            destructive = true,
        )
    }
}

@Composable
private fun SavedHubRow(
    state: MelodiousUiState,
    hub: SavedHub,
    busy: Boolean,
    onSwitch: () -> Unit,
    onRename: () -> Unit,
    onRemove: () -> Unit,
) {
    var menuOpen by remember { mutableStateOf(false) }
    val isActive = hub.id == state.activeHubId
    val online = hubOnline(state, hub)
    ListRow(
        title = hub.name,
        modifier = if (online) Modifier else Modifier.alpha(0.62f),
        subtitle = hubAddress(hub) + if (online) "" else " · Can't reach",
        leading = { IconTile(Icons.Filled.Router, size = 40) },
        trailing = {
            if (isActive) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    StatusDot(MelodiousColors.Live)
                    Text("Connected", fontSize = 13.sp, color = MelodiousColors.Live)
                }
            } else if (online) {
                Text("Online", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            } else {
                Text("Can't reach", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            Box {
                IconButton(onClick = { menuOpen = true }, enabled = !busy) {
                    Icon(Icons.Filled.MoreVert, contentDescription = "Hub options")
                }
                DropdownMenu(expanded = menuOpen, onDismissRequest = { menuOpen = false }) {
                    DropdownMenuItem(
                        text = { Text("Rename") },
                        onClick = { menuOpen = false; onRename() },
                    )
                    DropdownMenuItem(
                        text = { Text("Remove") },
                        onClick = { menuOpen = false; onRemove() },
                    )
                }
            }
        },
        enabled = !busy,
        onClick = if (isActive) null else onSwitch,
    )
}

/** Rename sheet shared by the hub list and the name prompt. Returns the error to show, if any. */
@Composable
private fun HubRenameDialog(
    currentName: String,
    otherNames: List<String>,
    title: String = "Rename hub",
    confirmLabel: String = "Save",
    dismissLabel: String = "Cancel",
    hint: String = "Names must be different from your other hubs.",
    onDismiss: () -> Unit,
    onSave: (String) -> String?,
) {
    var name by rememberSaveable(currentName) { mutableStateOf(currentName) }
    var error by rememberSaveable(currentName) { mutableStateOf<String?>(null) }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(hint, fontSize = 14.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                OutlinedTextField(
                    value = name,
                    onValueChange = { name = it; error = null },
                    label = { Text("Hub name") },
                    singleLine = true,
                    isError = error != null,
                    supportingText = error?.let { { Text(it) } },
                    shape = RoundedCornerShape(16.dp),
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        },
        confirmButton = {
            TextButton(onClick = {
                val clean = name.trim()
                if (clean.isEmpty()) {
                    error = "Enter a name for this hub."
                    return@TextButton
                }
                if (HubNames.isNameTaken(clean, otherNames, currentName)) {
                    error = "That name is already used by another hub."
                    return@TextButton
                }
                onSave(clean)?.let { error = it } ?: onDismiss()
            }) { Text(confirmLabel) }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text(dismissLabel) } },
    )
}

/** The unsaved-changes question and the name prompt. Shown from every screen that can switch. */
@Composable
fun HubSwitchDialogs(state: MelodiousUiState, viewModel: MelodiousViewModel) {
    state.pendingSwitch?.let {
        val currentName = state.savedHubs.firstOrNull { hub -> hub.id == state.activeHubId }?.name
            ?: state.activeEndpoint?.host ?: "this hub"
        ConfirmDialog(
            title = "Switch hubs?",
            text = "You have unsaved changes on $currentName. Discard them and switch?",
            confirmLabel = "Discard and switch",
            onConfirm = viewModel::confirmSwitchHub,
            onDismiss = viewModel::cancelSwitchHub,
            destructive = true,
        )
    }
    state.namePrompt?.let { prompt ->
        val hub = state.savedHubs.firstOrNull { it.id == prompt.hubId }
        HubRenameDialog(
            currentName = prompt.suggestedName,
            otherNames = state.savedHubs.filter { it.id != prompt.hubId }.map { it.name },
            title = "Name this hub",
            confirmLabel = "Save name",
            dismissLabel = "Skip",
            hint = "Give this hub a name so you can tell it apart from the others." +
                if (hub != null) " Its address is ${hubAddress(hub)}." else "",
            onDismiss = viewModel::dismissHubName,
            onSave = viewModel::confirmHubName,
        )
    }
}

/**
 * The active hub's name in the app's top bar. A tap opens the switcher menu:
 * one more tap switches, like a browser profile switcher.
 */
@Composable
fun HubSwitcherBar(state: MelodiousUiState, viewModel: MelodiousViewModel, onOpenHub: () -> Unit) {
    val active = state.savedHubs.firstOrNull { it.id == state.activeHubId } ?: return
    var menuOpen by remember { mutableStateOf(false) }
    val busy = state.connection == HubConnection.CONNECTING || state.connection == HubConnection.SEARCHING
    Box(Modifier.fillMaxWidth()) {
        Row(
            Modifier.fillMaxWidth().clickable { menuOpen = true }.padding(horizontal = 16.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            StatusDot(if (hubOnline(state, active)) MelodiousColors.Live else MaterialTheme.colorScheme.onSurfaceVariant)
            Text(
                active.name,
                fontSize = 14.sp,
                fontWeight = FontWeight.Medium,
                maxLines = 1,
                overflow = androidx.compose.ui.text.style.TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
            Icon(Icons.Filled.ExpandMore, contentDescription = "Switch hub", tint = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        DropdownMenu(expanded = menuOpen, onDismissRequest = { menuOpen = false }) {
            state.savedHubs.forEach { hub ->
                val isActive = hub.id == state.activeHubId
                val online = hubOnline(state, hub)
                DropdownMenuItem(
                    text = {
                        Column {
                            Text(hub.name)
                            Text(
                                hubAddress(hub) + if (online) "" else " · Can't reach",
                                fontSize = 12.sp,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                    },
                    leadingIcon = {
                        StatusDot(if (online) MelodiousColors.Live else MaterialTheme.colorScheme.onSurfaceVariant)
                    },
                    trailingIcon = if (isActive) {
                        { Text("Connected", fontSize = 12.sp, color = MelodiousColors.Live) }
                    } else null,
                    enabled = !isActive && !busy,
                    onClick = {
                        menuOpen = false
                        viewModel.requestSwitchHub(hub.id)
                    },
                )
            }
            HorizontalDivider()
            DropdownMenuItem(
                text = { Text("Manage hubs…") },
                onClick = {
                    menuOpen = false
                    onOpenHub()
                },
            )
        }
    }
}
