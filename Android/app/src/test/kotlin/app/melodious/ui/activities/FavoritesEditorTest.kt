package app.melodious.ui.activities

import androidx.activity.ComponentActivity
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.assertTextContains
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import app.melodious.FavoritesUiState
import app.melodious.protocol.model.DeviceCommand
import app.melodious.protocol.model.Favorite
import app.melodious.protocol.model.FavoriteAction
import app.melodious.protocol.model.Favorites
import app.melodious.protocol.model.FavoritesReply
import app.melodious.protocol.model.HubDevice
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** Activities › ⋮ › Favorite channels: the list, the tuning-default note, and action tiles (#310). */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "w390dp-h2400dp")
class FavoritesEditorTest {
    @get:Rule val compose = createAndroidComposeRule<ComponentActivity>()

    private val devices = listOf(
        HubDevice(id = "20", name = "Cable box", commands = listOf(DeviceCommand("1"), DeviceCommand("2"))),
        HubDevice(id = "30", name = "Home Assistant", commands = listOf(DeviceCommand("Garage door"), DeviceCommand("Lamp"))),
    )
    private val kids = Favorite("s1", number = "2", name = "Kids", station = "s1")
    private val garage = Favorite("s2", number = "900", name = "Garage", station = "a1", action = FavoriteAction("30", "Garage door"))

    private fun loaded(list: List<Favorite>, actionTiles: Boolean = true, max: Int = 64) =
        FavoritesUiState(activityId = "1", deviceId = "20").loaded(
            FavoritesReply(exists = true, canCreate = true, reason = "", etag = "\"e\"", max = max, actionTiles = actionTiles, positions = list),
        )

    private class Calls {
        var saves = 0
    }

    /** Shows the editor over a state the callbacks update, as the ViewModel would. */
    private fun show(
        initial: FavoritesUiState,
        tuningDefault: Boolean? = true,
        ipFavorites: Boolean = false,
        activityName: String = "Watch TV",
        deviceName: String = "Cable box",
    ): Pair<Calls, () -> FavoritesUiState> {
        val calls = Calls()
        var current by mutableStateOf(initial)
        compose.setContent {
            MaterialTheme {
                FavoritesContent(
                    open = current,
                    activityName = activityName,
                    deviceName = deviceName,
                    ipFavorites = ipFavorites,
                    sharing = listOf("Guest TV"),
                    tuningDefault = tuningDefault,
                    devices = devices,
                    logo = { null },
                    pickPicture = { done -> done("data:image/png;base64,AAAA") },
                    onChange = { current = current.copy(list = it) },
                    onSave = { calls.saves++ },
                    onClose = {},
                )
            }
        }
        return calls to { current }
    }

    @Test
    fun `lists channels and tiles, and says what each does`() {
        show(loaded(listOf(kids, garage)))
        compose.onNodeWithText("Kids").assertIsDisplayed()
        compose.onNodeWithText("Channel 2").assertIsDisplayed()
        compose.onNodeWithText("Garage").assertIsDisplayed()
        compose.onNodeWithText("Runs Home Assistant · Garage door").assertIsDisplayed()
        compose.onNodeWithText("“Guest TV” changes channels on the same device", substring = true).assertIsDisplayed()
        compose.onNodeWithText("Save").assertIsNotEnabled()
    }

    @Test
    fun `a TV activity that isn't the default is told plainly the remote won't show them there`() {
        show(loaded(listOf(kids)), tuningDefault = false)
        compose.onNodeWithText(
            "The remote won't show these favorites in “Watch TV” because it isn't the default activity for Cable box.",
        ).assertIsDisplayed()
        compose.onNodeWithText("one activity only", substring = true).assertDoesNotExist()
    }

    @Test
    fun `the tuning default activity is told the remote shows them there`() {
        show(loaded(listOf(kids)), tuningDefault = true)
        compose.onNodeWithText(
            "The remote shows these favorites in this activity because it is the default activity for Cable box.",
        ).assertIsDisplayed()
    }

    @Test
    fun `a Roku activity that is the default keeps the synced-apps sentence`() {
        show(
            loaded(listOf(kids)), tuningDefault = true, ipFavorites = true,
            activityName = "Watch using Roku", deviceName = "Roku",
        )
        compose.onNodeWithText(
            "The remote shows these favorites in this activity because it is the default activity for Roku. " +
                "Their order, names and which ones are shown are saved on the hub. Apps and channels " +
                "the device reports stay in its list, so a refresh brings back any you remove here.",
        ).assertIsDisplayed()
    }

    @Test
    fun `a Roku activity that isn't the default is told plainly, synced-apps sentence kept`() {
        show(
            loaded(listOf(kids)), tuningDefault = false, ipFavorites = true,
            activityName = "Roku in the bedroom", deviceName = "Roku",
        )
        compose.onNodeWithText(
            "The remote won't show these favorites in “Roku in the bedroom” because it isn't the default activity for Roku. " +
                "Their order, names and which ones are shown are saved on the hub. Apps and channels " +
                "the device reports stay in its list, so a refresh brings back any you remove here.",
        ).assertIsDisplayed()
        compose.onNodeWithText("because it controls Roku", substring = true).assertDoesNotExist()
    }

    @Test
    fun `Add action tile makes a tile with a picture, a device and a command, on the next free number`() {
        val (calls, state) = show(loaded(listOf(kids, garage)))
        compose.onNodeWithText("Add action tile").performScrollTo().assertIsEnabled().performClick()
        compose.onNodeWithText("Pick the command this tile runs.").assertIsDisplayed()
        // Done with nothing picked says why, and adds nothing.
        compose.onNodeWithText("Done").performClick()
        compose.onNodeWithText("Enter a name.").assertIsDisplayed()
        compose.runOnIdle { assertEquals(2, state().list.size) }
        compose.onNodeWithText("Upload picture").performClick()
        compose.onNodeWithText("Home Assistant").performClick()
        compose.onNodeWithText("Lamp").performClick()
        compose.onNodeWithTag("tileName").assertTextContains("Lamp")
        compose.onNodeWithTag("tileNow").assertTextContains("Runs Home Assistant · Lamp", substring = true)
        compose.onNodeWithTag("tileNow").assertTextContains("The remote sends 901 for this tile", substring = true)
        compose.onNodeWithText("Done").performClick()
        compose.runOnIdle {
            val tile = state().list.last()
            assertEquals(3, state().list.size)
            assertEquals("901", tile.number)
            assertEquals("Lamp", tile.name)
            assertEquals(FavoriteAction("30", "Lamp"), tile.action)
            assertEquals("data:image/png;base64,AAAA", tile.upload)
            assertTrue(state().dirty)
            val sent = Favorites.saveBody("20", "\"e\"", state().list).toString()
            assertTrue(sent, sent.contains(""""action":{"deviceId":"30","command":"Lamp"}"""))
        }
        compose.onNodeWithText("Runs Home Assistant · Lamp").assertIsDisplayed()
        compose.onNodeWithText("Nothing reaches the hub until you save.").assertIsDisplayed()
        compose.onNodeWithText("Save").assertIsEnabled().performClick()
        compose.runOnIdle { assertEquals(1, calls.saves) }
    }

    @Test
    fun `a tile opens its own sheet, and a channel the channel sheet`() {
        show(loaded(listOf(kids, garage)))
        compose.onNodeWithText("Garage").performClick()
        compose.onNodeWithText("Edit action tile").assertIsDisplayed()
        compose.onNodeWithTag("tileNow").assertTextContains("The remote sends 900 for this tile", substring = true)
    }

    @Test
    fun `an older hub offers no action tiles and says to update`() {
        show(loaded(listOf(kids), actionTiles = false))
        compose.onNodeWithText("Add action tile").assertDoesNotExist()
        compose.onNodeWithText("Update the hub to add action tiles", substring = true).assertIsDisplayed()
        compose.onNodeWithText("Add a favorite").assertIsEnabled()
    }

    @Test
    fun `moves and deletes a favorite, and a full list offers no more`() {
        val (_, state) = show(loaded(listOf(kids, garage), max = 2))
        compose.onNodeWithText("Add a favorite").performScrollTo().assertIsNotEnabled()
        compose.onNodeWithText("Add action tile").assertIsNotEnabled()
        compose.onNodeWithText("A device can have at most 2 favorites.").assertIsDisplayed()
        compose.onNodeWithContentDescription("Move Garage up").performClick()
        compose.runOnIdle { assertEquals(listOf("Garage", "Kids"), state().list.map { it.name }) }
        compose.onNodeWithContentDescription("Delete Kids").performClick()
        compose.runOnIdle {
            assertEquals(listOf("Garage"), state().list.map { it.name })
            assertTrue(state().dirty)
        }
    }

    @Test
    fun `an activity that can't have favorites says why and offers nothing`() {
        show(FavoritesUiState(activityId = "1", deviceId = "", blocked = FavoritesUiState.NO_DEVICE))
        compose.onNodeWithText("This activity doesn't change channels.", substring = true).assertIsDisplayed()
        compose.onNodeWithText("Add a favorite").assertDoesNotExist()
        assertFalse(FavoritesUiState(activityId = "1", deviceId = "", blocked = FavoritesUiState.NO_DEVICE).dirty)
    }
}
