package app.melodious.ui.activities

import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.material.icons.outlined.Delete
import androidx.compose.material.icons.outlined.Tv
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.melodious.FavoritesUiState
import app.melodious.MelodiousUiState
import app.melodious.MelodiousViewModel
import app.melodious.protocol.graph.SequenceStep
import app.melodious.protocol.model.Favorite
import app.melodious.protocol.model.FavoriteAction
import app.melodious.protocol.model.Favorites
import app.melodious.protocol.model.HubDevice
import app.melodious.ui.components.ConfirmDialog
import app.melodious.ui.theme.MelodiousColors
import kotlinx.coroutines.launch

// ============================================================================
// Activities › ⋮ › Favorite channels
// ============================================================================

/** A sheet over the editor. [key] is the favorite being edited; null adds one. */
private sealed interface FavoriteSheet {
    data class Channel(val key: String?) : FavoriteSheet
    data class Tile(val key: String?) : FavoriteSheet
}

/** Asks for a picture and hands back a logo (a PNG data URL), or null when none was made. */
typealias PickPicture = (onPicked: (String?) -> Unit) -> Unit

/**
 * The favorite channels a screen remote lists for an activity: add, edit, reorder and delete,
 * each with a picture, and action tiles (#310), which run a device command instead of tuning.
 * Nothing reaches the hub until Save.
 */
@Composable
fun FavoritesEditor(state: MelodiousUiState, viewModel: MelodiousViewModel) {
    val open = state.favorites ?: return
    val activity = state.activity(open.activityId)
    var confirmClose by remember { mutableStateOf(false) }
    val close = { if (open.dirty) confirmClose = true else viewModel.closeFavorites() }
    BackHandler(onBack = close)

    val scope = rememberCoroutineScope()
    var pending by remember { mutableStateOf<((String?) -> Unit)?>(null) }
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.GetContent()) { uri ->
        val done = pending
        pending = null
        if (uri != null && done != null) scope.launch { done(viewModel.logoFromPicture(uri)) }
    }

    val role = Favorites.favoritesRole(activity)
    val ipFavorites = role != null && role.first != "ChannelChangingActivityRole"
    FavoritesContent(
        open = open,
        activityName = activity?.name.orEmpty(),
        deviceName = state.device(open.deviceId)?.name ?: "the channel device",
        ipFavorites = ipFavorites,
        sharing = Favorites.sharingActivities(state.activities, open.deviceId, open.activityId),
        tuningDefault = Favorites.isTuningDefault(state.configSnapshot, open.activityId),
        devices = state.devices.filter { it.commands.isNotEmpty() },
        logo = viewModel::favoriteLogo,
        pickPicture = { done -> pending = done; picker.launch("image/*") },
        onChange = viewModel::updateFavorites,
        onSave = viewModel::saveFavorites,
        onClose = close,
    )

    if (confirmClose) {
        ConfirmDialog(
            title = "Discard changes?",
            text = "Nothing has been saved to the hub yet.",
            confirmLabel = "Discard",
            destructive = true,
            onConfirm = viewModel::closeFavorites,
            onDismiss = { confirmClose = false },
        )
    }
}

/** The editor without its ViewModel and picture picker, so tests can show any state. */
@Composable
fun FavoritesContent(
    open: FavoritesUiState,
    activityName: String,
    deviceName: String,
    ipFavorites: Boolean = false,
    sharing: List<String>,
    tuningDefault: Boolean?,
    devices: List<HubDevice>,
    logo: suspend (String) -> ImageBitmap?,
    pickPicture: PickPicture,
    onChange: (List<Favorite>) -> Unit,
    onSave: () -> Unit,
    onClose: () -> Unit,
) {
    var sheet by remember { mutableStateOf<FavoriteSheet?>(null) }
    val muted = MaterialTheme.colorScheme.onSurfaceVariant
    val list = open.list
    val full = list.size >= open.max
    val busy = open.saving || open.loading

    Surface(color = MaterialTheme.colorScheme.background) {
        Column(Modifier.fillMaxSize().statusBarsPadding().navigationBarsPadding()) {
            Row(Modifier.fillMaxWidth().padding(horizontal = 4.dp, vertical = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                IconButton(onClick = onClose) { Icon(Icons.Filled.Close, contentDescription = "Close") }
                Column(Modifier.weight(1f)) {
                    Text("Favorite channels", fontSize = 18.sp, fontWeight = FontWeight.Medium)
                    Text(activityName, fontSize = 13.sp, color = muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
                Button(onClick = onSave, enabled = open.dirty && !open.saving, modifier = Modifier.padding(end = 8.dp)) {
                    if (open.saving) CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp, color = MaterialTheme.colorScheme.onPrimary)
                    else Text("Save")
                }
            }

            Column(
                Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(start = 16.dp, end = 16.dp, bottom = 32.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                if (open.blocked != null) {
                    Text(open.blocked, fontSize = 15.sp, lineHeight = 21.sp, modifier = Modifier.padding(4.dp))
                    return@Column
                }
                if (open.loading || open.reply == null) {
                    CircularProgressIndicator(Modifier.padding(24.dp).size(28.dp), strokeWidth = 3.dp)
                    return@Column
                }
                val shared = when (sharing.size) {
                    0 -> ""
                    1 -> " “${sharing[0]}” changes channels on the same device and shows the same list."
                    else -> " ${sharing.joinToString(", ") { "“$it”" }} change channels on the same device and show the same list."
                }
                Text(
                    "The remote lists these channels in this activity. Choosing one sends its number to $deviceName.$shared",
                    fontSize = 14.sp, lineHeight = 20.sp, color = muted, modifier = Modifier.padding(horizontal = 4.dp),
                )
                // @HGBaum's finding on an Elite (#310): one grid at a time, the tuning default's.
                if (ipFavorites) {
                    Text(
                        "The remote lists these favorites in this activity because it controls $deviceName. " +
                            "Their order, names and which ones are shown are saved on the hub. Apps and channels " +
                            "the device reports stay in its list, so a refresh brings back any you remove here.",
                        fontSize = 13.sp, lineHeight = 18.sp, color = muted, modifier = Modifier.padding(horizontal = 4.dp),
                    )
                } else {
                    Text(
                        "A remote shows favorites in one activity only: the one set as the hub's default for watching TV." +
                            if (tuningDefault == false) " \u201c$activityName\u201d isn't that activity, so the remote won't list these in it." else "",
                        fontSize = 13.sp, lineHeight = 18.sp, color = muted, modifier = Modifier.padding(horizontal = 4.dp),
                    )
                }

                if (list.isEmpty()) {
                    Text("No favorite channels yet.", fontSize = 14.sp, color = MaterialTheme.colorScheme.outline, modifier = Modifier.padding(4.dp))
                }
                list.forEachIndexed { i, favorite ->
                    FavoriteRow(
                        favorite = favorite,
                        subtitle = favorite.action?.let { Favorites.tileSummary(it, devices.firstOrNull { d -> d.id == it.deviceId }?.name) }
                            ?: "Channel ${favorite.number}",
                        logo = logo,
                        canMoveUp = i > 0 && !busy,
                        canMoveDown = i < list.lastIndex && !busy,
                        enabled = !busy,
                        onMove = { step -> onChange(Favorites.move(list, i, step)) },
                        onDelete = { onChange(list.filterIndexed { j, _ -> j != i }) },
                        onClick = { sheet = if (favorite.action != null) FavoriteSheet.Tile(favorite.key) else FavoriteSheet.Channel(favorite.key) },
                    )
                }

                OutlinedButton(
                    onClick = { sheet = FavoriteSheet.Channel(null) },
                    enabled = !full && !busy,
                    modifier = Modifier.fillMaxWidth().heightIn(min = 52.dp),
                ) { Text("Add a favorite") }
                if (open.reply.actionTiles) {
                    OutlinedButton(
                        onClick = { sheet = FavoriteSheet.Tile(null) },
                        enabled = !full && !busy,
                        modifier = Modifier.fillMaxWidth().heightIn(min = 52.dp),
                    ) { Text("Add action tile") }
                    Text(
                        "An action tile sits in the grid like a channel, with its own picture, and runs a device command " +
                            "when chosen: a Home Assistant action, for example.",
                        fontSize = 13.sp, lineHeight = 18.sp, color = muted, modifier = Modifier.padding(horizontal = 4.dp),
                    )
                } else {
                    Text(
                        "Update the hub to add action tiles, which run a device command from the favorites grid.",
                        fontSize = 13.sp, lineHeight = 18.sp, color = muted, modifier = Modifier.padding(horizontal = 4.dp),
                    )
                }
                if (full) Text("A device can have at most ${open.max} favorites.", fontSize = 13.sp, color = muted, modifier = Modifier.padding(horizontal = 4.dp))
                if (open.dirty) Text("Nothing reaches the hub until you save.", fontSize = 13.sp, color = muted, modifier = Modifier.padding(horizontal = 4.dp))
            }
        }
    }

    fun put(updated: Favorite, existing: Favorite?) {
        onChange(if (existing == null) list + updated else list.map { if (it.key == existing.key) updated else it })
        sheet = null
    }
    when (val s = sheet) {
        is FavoriteSheet.Channel -> {
            val existing = s.key?.let { key -> list.firstOrNull { it.key == key } }
            ChannelSheet(
                initial = existing ?: remember(s) { Favorites.newFavorite() },
                isNew = existing == null,
                others = list.filter { it.key != existing?.key },
                logo = logo, pickPicture = pickPicture,
                onDone = { put(it, existing) }, onDismiss = { sheet = null },
            )
        }
        is FavoriteSheet.Tile -> {
            val existing = s.key?.let { key -> list.firstOrNull { it.key == key } }
            TileSheet(
                initial = existing ?: remember(s) { Favorites.newActionTile(list) },
                isNew = existing == null,
                others = list.filter { it.key != existing?.key },
                devices = devices,
                logo = logo, pickPicture = pickPicture,
                onDone = { put(it, existing) }, onDismiss = { sheet = null },
            )
        }
        null -> Unit
    }
}

@Composable
private fun FavoriteRow(
    favorite: Favorite,
    subtitle: String,
    logo: suspend (String) -> ImageBitmap?,
    canMoveUp: Boolean,
    canMoveDown: Boolean,
    enabled: Boolean,
    onMove: (Int) -> Unit,
    onDelete: () -> Unit,
    onClick: () -> Unit,
) {
    val label = favorite.name.ifBlank { "this favorite" }
    Row(
        Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(20.dp))
            .background(MelodiousColors.Card)
            .padding(start = 12.dp, end = 2.dp, top = 8.dp, bottom = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Row(
            Modifier.weight(1f).clip(RoundedCornerShape(12.dp))
                .clickable(enabled = enabled, role = Role.Button, onClickLabel = "Edit $label", onClick = onClick),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            LogoTile(favorite, logo, size = 48)
            Column(Modifier.weight(1f)) {
                Text(favorite.name, fontSize = 16.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(subtitle, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
        }
        IconButton(onClick = { onMove(-1) }, enabled = canMoveUp) { Icon(Icons.Filled.KeyboardArrowUp, contentDescription = "Move $label up") }
        IconButton(onClick = { onMove(1) }, enabled = canMoveDown) { Icon(Icons.Filled.KeyboardArrowDown, contentDescription = "Move $label down") }
        IconButton(onClick = onDelete, enabled = enabled) { Icon(Icons.Outlined.Delete, contentDescription = "Delete $label") }
    }
}

/** A favorite's picture in a tile; a TV glyph when it has none or the hub doesn't hold it. */
@Composable
private fun LogoTile(favorite: Favorite, logo: suspend (String) -> ImageBitmap?, size: Int) {
    val picture by produceState<ImageBitmap?>(null, favorite.upload, favorite.logo) {
        value = if (favorite.upload.isNotEmpty()) {
            runCatching {
                val bytes = android.util.Base64.decode(favorite.upload.substringAfter(','), android.util.Base64.DEFAULT)
                android.graphics.BitmapFactory.decodeByteArray(bytes, 0, bytes.size)?.asImageBitmap()
            }.getOrNull()
        } else if (favorite.logo.isNotEmpty()) {
            runCatching { logo(favorite.logo) }.getOrNull()
        } else null
    }
    Box(
        Modifier.size(size.dp).clip(RoundedCornerShape(12.dp)).background(MaterialTheme.colorScheme.surfaceContainerHighest),
        contentAlignment = Alignment.Center,
    ) {
        val shown = picture
        if (shown != null) Image(bitmap = shown, contentDescription = null, modifier = Modifier.fillMaxSize().padding(4.dp))
        else Icon(Icons.Outlined.Tv, contentDescription = null, tint = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.size((size / 2).dp))
    }
}

@Composable
private fun PictureField(
    favorite: Favorite,
    logo: suspend (String) -> ImageBitmap?,
    pickPicture: PickPicture,
    onChange: (Favorite) -> Unit,
    onProblem: (String) -> Unit,
) {
    val has = favorite.upload.isNotEmpty() || favorite.logo.isNotEmpty()
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        LogoTile(favorite, logo, size = 72)
        Column {
            OutlinedButton(onClick = {
                pickPicture { picked ->
                    if (picked == null) onProblem("That file isn't a picture this phone can open.")
                    else onChange(favorite.copy(upload = picked))
                }
            }) { Text(if (has) "Replace picture" else "Upload picture") }
            if (has) TextButton(onClick = { onChange(favorite.copy(upload = "", logo = "", image = "")) }) { Text("Remove picture") }
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun ChannelSheet(
    initial: Favorite,
    isNew: Boolean,
    others: List<Favorite>,
    logo: suspend (String) -> ImageBitmap?,
    pickPicture: PickPicture,
    onDone: (Favorite) -> Unit,
    onDismiss: () -> Unit,
) {
    var draft by remember { mutableStateOf(initial) }
    var errors by remember { mutableStateOf(emptyMap<String, String>()) }
    var problem by remember { mutableStateOf("") }
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
    ) {
        Column(Modifier.padding(horizontal = 16.dp).imePadding().verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Text(if (isNew) "Add a favorite" else "Edit favorite", fontSize = 20.sp, fontWeight = FontWeight.Medium)
            OutlinedTextField(
                value = draft.name, onValueChange = { draft = draft.copy(name = it.take(64)) },
                label = { Text("Name") }, singleLine = true, isError = "name" in errors,
                supportingText = errors["name"]?.let { { Text(it) } },
                shape = RoundedCornerShape(16.dp), modifier = Modifier.fillMaxWidth(),
            )
            OutlinedTextField(
                value = draft.number, onValueChange = { draft = draft.copy(number = it.take(Favorites.NUMBER_MAX)) },
                label = { Text("Channel number") }, singleLine = true, isError = "number" in errors,
                supportingText = { Text(errors["number"] ?: "The digits the remote sends, such as 12 or 12-1.") },
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                shape = RoundedCornerShape(16.dp), modifier = Modifier.fillMaxWidth(),
            )
            PictureField(draft, logo, pickPicture, onChange = { draft = it; problem = "" }, onProblem = { problem = it })
            if (problem.isNotEmpty()) Text(problem, fontSize = 13.sp, color = MaterialTheme.colorScheme.error)
            Text(
                "Any picture works; it is scaled to fit a square and keeps its transparent parts. The remote shows it small, so a simple logo reads best.",
                fontSize = 13.sp, lineHeight = 18.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Button(
                onClick = {
                    errors = Favorites.errors(draft, others)
                    if (errors.isEmpty()) onDone(draft.copy(name = draft.name.trim(), number = draft.number.trim()))
                },
                modifier = Modifier.fillMaxWidth().heightIn(min = 52.dp),
            ) { Text("Done") }
            Spacer(Modifier.size(12.dp))
        }
    }
}

/**
 * One action tile: a picture, a device and a command. Its number is chosen for it (the lowest
 * from 900 up that no favorite uses) and shown, not asked for.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun TileSheet(
    initial: Favorite,
    isNew: Boolean,
    others: List<Favorite>,
    devices: List<HubDevice>,
    logo: suspend (String) -> ImageBitmap?,
    pickPicture: PickPicture,
    onDone: (Favorite) -> Unit,
    onDismiss: () -> Unit,
) {
    var draft by remember { mutableStateOf(initial) }
    var nameTouched by remember { mutableStateOf(!isNew) }
    var problem by remember { mutableStateOf("") }
    val action = draft.action ?: FavoriteAction("", "")
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
    ) {
        Column(Modifier.fillMaxHeight(0.92f).padding(horizontal = 16.dp).imePadding(), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(if (isNew) "Add action tile" else "Edit action tile", fontSize = 20.sp, fontWeight = FontWeight.Medium, modifier = Modifier.weight(1f))
                Button(onClick = {
                    val errors = Favorites.errors(draft, others)
                    problem = errors["name"] ?: errors["action"] ?: errors["number"] ?: ""
                    if (errors.isEmpty()) onDone(draft.copy(name = draft.name.trim()))
                }) { Text("Done") }
            }
            OutlinedTextField(
                value = draft.name, onValueChange = { draft = draft.copy(name = it.take(64)); nameTouched = true },
                label = { Text("Name") }, singleLine = true,
                shape = RoundedCornerShape(16.dp), modifier = Modifier.fillMaxWidth().testTag("tileName"),
            )
            PictureField(draft, logo, pickPicture, onChange = { draft = it; problem = "" }, onProblem = { problem = it })
            Text(
                if (action.command.isNotEmpty()) {
                    "${Favorites.tileSummary(action, devices.firstOrNull { it.id == action.deviceId }?.name)}. " +
                        "The remote sends ${draft.number} for this tile; the hub runs the command instead of tuning."
                } else "Pick the command this tile runs.",
                fontSize = 13.sp, lineHeight = 18.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.testTag("tileNow"),
            )
            if (problem.isNotEmpty()) Text(problem, fontSize = 13.sp, color = MaterialTheme.colorScheme.error)
            CommandPicker(
                devices = devices,
                selected = action.takeIf { it.command.isNotEmpty() }?.let { SequenceStep.Command(it.deviceId, it.command) },
                modifier = Modifier.weight(1f),
            ) { picked ->
                draft = draft.copy(
                    action = FavoriteAction(picked.deviceId, picked.command),
                    name = if (nameTouched) draft.name else picked.command.take(64),
                )
                problem = ""
            }
        }
    }
}
