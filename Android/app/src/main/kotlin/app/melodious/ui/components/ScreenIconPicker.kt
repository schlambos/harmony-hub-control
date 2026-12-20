package app.melodious.ui.components

import android.content.res.AssetManager
import android.graphics.BitmapFactory
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.melodious.protocol.model.ScreenIcon
import app.melodious.protocol.model.ScreenIcons

/** Where the icon pictures are in the app's assets: `<FunctionId>.png`, 96 by 96, white on clear. */
const val SCREEN_ICON_ASSETS = "screen-icons"

/**
 * The pictures of the icons a remote with a screen draws (#310): @HGBaum's redrawn set (CC0),
 * rendered from `tools/webui-sim/public/icons/screen/<FunctionId>.svg`. Each is decoded once.
 */
object ScreenIconArt {
    private val cache = HashMap<Int, ImageBitmap?>()

    /** The picture for a FunctionId, or null when the app carries none for it. */
    fun load(assets: AssetManager, functionId: Int): ImageBitmap? = synchronized(cache) {
        if (functionId in cache) return cache[functionId]
        val picture = runCatching {
            assets.open("$SCREEN_ICON_ASSETS/$functionId.png").use(BitmapFactory::decodeStream)?.asImageBitmap()
        }.getOrNull()
        cache[functionId] = picture
        picture
    }
}

/**
 * A preview of the icon a remote with a screen draws for a FunctionId (#310): its picture, or a
 * small text mark where the app has no picture for it. The remote draws its own; this only shows
 * which icon it is. [art] finds the picture (tests pass their own).
 */
@Composable
fun ScreenIconTile(
    functionId: Int,
    modifier: Modifier = Modifier,
    art: ((Int) -> ImageBitmap?)? = null,
) {
    val icon = ScreenIcons.byId(functionId)
    val assets = LocalContext.current.assets
    val picture = remember(functionId, art) {
        if (icon == null) null else (art ?: { id -> ScreenIconArt.load(assets, id) })(functionId)
    }
    Box(
        modifier
            .size(width = 44.dp, height = if (picture != null) 40.dp else 32.dp)
            .clip(RoundedCornerShape(8.dp))
            // The pictures are white strokes, drawn for a dark tile.
            .background(if (picture != null) ScreenIconTileDark else MaterialTheme.colorScheme.surfaceContainerHighest)
            .testTag(if (picture != null) "screenIconPicture" else "screenIconMark"),
        contentAlignment = Alignment.Center,
    ) {
        if (picture != null) {
            Image(bitmap = picture, contentDescription = null, modifier = Modifier.size(30.dp))
        } else {
            Text(
                icon?.mark ?: "–",
                fontSize = 11.sp,
                fontWeight = FontWeight.SemiBold,
                color = icon?.tint?.let(::tintColor) ?: MaterialTheme.colorScheme.onSurface,
                maxLines = 1,
            )
        }
    }
}

private val ScreenIconTileDark = Color(0xFF1C1F24)

private fun tintColor(tint: String): Color = when (tint) {
    "red" -> Color(0xFFFF6B6B)
    "green" -> Color(0xFF5DD39E)
    "blue" -> Color(0xFF6AA9FF)
    "yellow" -> Color(0xFFFFD166)
    "purple" -> Color(0xFFB794F6)
    "teal" -> Color(0xFF4FD1C5)
    else -> Color.Unspecified
}

/**
 * The icon picker: search, then the 98 icons the Elite draws, plus "No icon". Calls [onPick] with
 * the chosen FunctionId (0 for none) and closes.
 */
@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
fun ScreenIconPicker(
    current: Int,
    onPick: (Int) -> Unit,
    onDismiss: () -> Unit,
) {
    var query by rememberSaveable { mutableStateOf("") }
    val icons = remember(query) { ScreenIcons.search(query) }
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
    ) {
        Column(
            Modifier.fillMaxHeight(0.9f).padding(horizontal = 20.dp).imePadding(),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text("Icon", style = MaterialTheme.typography.titleLarge)
            Text(
                "The remote draws its own picture for the icon you pick. These are a preview.",
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                fontSize = 13.sp,
            )
            OutlinedTextField(
                value = query,
                onValueChange = { query = it },
                label = { Text("Search icons") },
                singleLine = true,
                shape = RoundedCornerShape(16.dp),
            )
            Column(Modifier.weight(1f).verticalScroll(rememberScrollState())) {
                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    IconChoice(null, selected = ScreenIcons.clean(current) == 0) { onPick(0) }
                    icons.forEach { icon -> IconChoice(icon, selected = ScreenIcons.clean(current) == icon.id) { onPick(icon.id) } }
                }
            }
        }
    }
}

@Composable
private fun IconChoice(icon: ScreenIcon?, selected: Boolean, onPick: () -> Unit) {
    Column(
        Modifier
            .width(104.dp)
            .heightIn(min = 64.dp)
            .clip(RoundedCornerShape(12.dp))
            .border(
                width = if (selected) 2.dp else 1.dp,
                color = if (selected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.outlineVariant,
                shape = RoundedCornerShape(12.dp),
            )
            .clickable(role = Role.Button, onClickLabel = icon?.let { "${it.name} (${it.id})" } ?: "No icon", onClick = onPick)
            .padding(8.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        ScreenIconTile(icon?.id ?: 0)
        Text(
            icon?.let { "${it.name} (${it.id})" } ?: "No icon",
            fontSize = 11.sp,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            textAlign = TextAlign.Center,
            maxLines = 2,
        )
    }
}
