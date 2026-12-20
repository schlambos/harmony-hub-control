package app.melodious.ui.settings

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.melodious.MelodiousUiState
import app.melodious.MelodiousViewModel
import app.melodious.RestoreUiState
import app.melodious.protocol.model.OwnerBundleRestore
import app.melodious.ui.components.ConfirmDialog
import app.melodious.ui.components.DetailPage
import app.melodious.ui.components.GroupDivider
import app.melodious.ui.components.ListGroup
import app.melodious.ui.components.SectionLabel
import app.melodious.ui.components.StatusDot
import app.melodious.ui.components.SwitchRow
import app.melodious.ui.theme.MelodiousColors

// ============================================================================
// Settings › Back up and restore
// ============================================================================

/** What the file picker offers: a backup is JSON, but some file apps only know it as a document. */
private val BACKUP_MIME_TYPES = arrayOf("application/json", "text/plain", "application/octet-stream", "*/*")

@Composable
fun RestoreScreen(state: MelodiousUiState, viewModel: MelodiousViewModel, onBack: () -> Unit) {
    LaunchedEffect(Unit) { viewModel.openRestore() }
    val openFile = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) viewModel.pickRestoreFile(uri)
    }
    val saveFile = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        if (uri != null) viewModel.saveBackup(uri)
    }
    DetailPage(title = "Back up and restore", onBack = onBack) { pad ->
        RestoreContent(
            restore = state.restore,
            connected = state.isConnected,
            modifier = Modifier.padding(pad),
            onSaveBackup = { saveFile.launch("harmony-owner-bundle.json") },
            onPickFile = { openFile.launch(BACKUP_MIME_TYPES) },
            onAccounts = viewModel::setRestoreAccounts,
            onDevicesOnly = viewModel::setRestoreDevicesOnly,
            onRestore = viewModel::runRestore,
        )
    }
}

/** The screen without its file pickers and ViewModel, so tests can show any state. */
@Composable
fun RestoreContent(
    restore: RestoreUiState,
    connected: Boolean,
    onSaveBackup: () -> Unit,
    onPickFile: () -> Unit,
    onAccounts: (Boolean) -> Unit,
    onDevicesOnly: (Boolean) -> Unit,
    onRestore: () -> Unit,
    modifier: Modifier = Modifier,
) {
    var confirm by remember { mutableStateOf(false) }
    val plan = restore.plan
    val muted = MaterialTheme.colorScheme.onSurfaceVariant

    Column(
        modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(horizontal = 16.dp, vertical = 8.dp),
        verticalArrangement = Arrangement.spacedBy(20.dp),
    ) {
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionLabel("Back up")
            Text(
                "Saves one file with the hub's devices, activities, button maps and settings. It holds your Wi-Fi " +
                    "and MQTT passwords, so keep it private.",
                fontSize = 14.sp, lineHeight = 20.sp, color = muted,
            )
            if (restore.support?.signInOn == false) {
                Text(
                    "Turn on web sign-in on the hub to include your Logitech account files.",
                    fontSize = 13.sp, color = muted,
                )
            }
            OutlinedButton(
                onClick = onSaveBackup,
                enabled = connected && !restore.savingBackup,
                modifier = Modifier.fillMaxWidth().height(52.dp),
            ) {
                if (restore.savingBackup) {
                    CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
                    Spacer(Modifier.size(10.dp))
                    Text("Saving…")
                } else {
                    Text("Save a backup")
                }
            }
        }

        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionLabel("Restore from a backup")
            Text(
                "Pick a backup file. Nothing is sent to the hub until you confirm the restore.",
                fontSize = 14.sp, lineHeight = 20.sp, color = muted,
            )
            if (restore.hubTooOld) {
                Notice(
                    "This hub's software is too old to restore from the app. Update the hub, or restore from its web page.",
                    warn = true,
                )
            }
            OutlinedButton(
                onClick = onPickFile,
                enabled = !restore.busy,
                modifier = Modifier.fillMaxWidth().height(52.dp),
            ) { Text(if (restore.bundle == null && restore.fileProblem == null) "Pick a backup file" else "Pick a different file") }
            if (restore.fileName.isNotEmpty()) {
                val size = restore.bundle?.let { " · " + OwnerBundleRestore.formatBytes(it.trim().toByteArray(Charsets.UTF_8).size.toLong()) }.orEmpty()
                Text(restore.fileName + size, fontSize = 13.sp, color = muted)
            }
            restore.fileProblem?.let { Notice(it, error = true) }
        }

        if (plan != null) {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp), modifier = Modifier.testTag("restorePlan")) {
                SectionLabel(
                    when (plan.relation) {
                        OwnerBundleRestore.SAME_HUB -> "From this hub"
                        OwnerBundleRestore.OTHER_HUB -> "From another hub"
                        else -> "From an older backup"
                    },
                )
                Notice(plan.headline, warn = plan.relation != OwnerBundleRestore.SAME_HUB)
                BulletList("Will be restored", plan.restore)
                if (plan.skip.isNotEmpty()) BulletList("Will be skipped", plan.skip)
                ListGroup {
                    SwitchRow(
                        title = "Devices only",
                        subtitle = "With their functions and protocols; everything else stays as it is",
                        checked = restore.devicesOnly,
                        onCheckedChange = onDevicesOnly,
                    )
                    if (restore.offersAccounts) {
                        GroupDivider()
                        SwitchRow(
                            title = "Also bring the Logitech account files",
                            subtitle = "From the other hub. This hub keeps its own id",
                            checked = restore.accounts,
                            onCheckedChange = onAccounts,
                        )
                    }
                }
                Button(
                    onClick = { confirm = true },
                    enabled = restore.canRestore,
                    colors = ButtonDefaults.buttonColors(
                        containerColor = MaterialTheme.colorScheme.error,
                        contentColor = MaterialTheme.colorScheme.onError,
                    ),
                    modifier = Modifier.fillMaxWidth().height(52.dp),
                ) {
                    if (restore.busy) {
                        CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp, color = MaterialTheme.colorScheme.onError)
                        Spacer(Modifier.size(10.dp))
                        Text("Restoring…")
                    } else {
                        Text(if (restore.devicesOnly) "Restore devices" else "Restore backup")
                    }
                }
            }
        }

        restore.error?.let { Notice(it, error = true) }

        restore.result?.let { result ->
            Column(verticalArrangement = Arrangement.spacedBy(10.dp), modifier = Modifier.testTag("restoreResult")) {
                SectionLabel("Restored")
                Notice(result.message.ifBlank { "Backup restored." })
                if (result.restored.isNotEmpty()) BulletList("Restored", result.restored)
                if (result.skipped.isNotEmpty()) BulletList("Skipped", result.skipped)
                if (result.rebootRecommended) {
                    Notice(
                        "Restart the hub to finish: unplug it, wait ten seconds, and plug it back in. The restored " +
                            "remote settings, account files and two-screen setting load when it starts.",
                        warn = true,
                    )
                }
                Text(
                    "Devices that pair with the hub itself, such as a TV on the network or a Bluetooth device, " +
                        "aren't in a backup. On a new or replaced hub, pair each one again from its page.",
                    fontSize = 13.sp, lineHeight = 19.sp, color = muted,
                )
            }
        }
        Spacer(Modifier.height(16.dp))
    }

    if (confirm && plan != null) {
        ConfirmDialog(
            title = if (restore.devicesOnly) "Replace this hub's devices?" else "Replace this hub's setup?",
            text = if (restore.devicesOnly) {
                "The hub's devices, functions and protocols are replaced by the backup's. Everything else stays as " +
                    "it is. The hub keeps a copy of the current lists first."
            } else {
                "The hub's devices, activities, button maps and settings are replaced by the backup's. " +
                    "The hub keeps a copy of the current files first."
            },
            confirmLabel = "Restore",
            destructive = true,
            onConfirm = onRestore,
            onDismiss = { confirm = false },
        )
    }
}

@Composable
private fun Notice(text: String, warn: Boolean = false, error: Boolean = false) {
    val color: Color = when {
        error -> MaterialTheme.colorScheme.error
        warn -> MelodiousColors.Warning
        else -> MelodiousColors.Live
    }
    ListGroup {
        Row(
            Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 14.dp),
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            StatusDot(color, Modifier.padding(top = 6.dp))
            Text(text, fontSize = 14.sp, lineHeight = 20.sp, modifier = Modifier.weight(1f))
        }
    }
}

@Composable
private fun BulletList(title: String, lines: List<String>) {
    Column(verticalArrangement = Arrangement.spacedBy(4.dp), modifier = Modifier.padding(horizontal = 4.dp)) {
        Text(title, fontSize = 14.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        lines.forEach { line -> Text("• $line", fontSize = 14.sp, lineHeight = 20.sp) }
    }
}
