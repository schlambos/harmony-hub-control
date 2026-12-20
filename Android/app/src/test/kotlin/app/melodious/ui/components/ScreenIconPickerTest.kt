package app.melodious.ui.components

import androidx.activity.ComponentActivity
import androidx.compose.material3.MaterialTheme
import androidx.compose.ui.test.assertCountEquals
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithTag
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextInput
import app.melodious.protocol.model.ScreenIcons
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** The on-screen button icon picker shows @HGBaum's pictures, and a text mark where one is missing (#310). */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "w390dp-h2400dp")
class ScreenIconPickerTest {
    @get:Rule val compose = createAndroidComposeRule<ComponentActivity>()

    @Test
    fun `the app's assets hold a picture for every icon the picker offers`() {
        val assets = compose.activity.assets
        for (icon in ScreenIcons.ALL) {
            val picture = ScreenIconArt.load(assets, icon.id)
            assertNotNull("picture for ${icon.id}", picture)
            assertEquals("${icon.id} width", 96, picture!!.width)
            assertEquals("${icon.id} height", 96, picture.height)
        }
        assertNull("an id the remote draws nothing for has no picture", ScreenIconArt.load(assets, 238))
    }

    @Test
    fun `a tile shows the icon's picture`() {
        compose.setContent { MaterialTheme { ScreenIconTile(195) } }
        compose.onNodeWithTag("screenIconPicture").assertIsDisplayed()
        compose.onNodeWithText("HOME").assertDoesNotExist()
    }

    @Test
    fun `a tile falls back to the text mark where the picture is missing`() {
        compose.setContent { MaterialTheme { ScreenIconTile(195, art = { null }) } }
        compose.onNodeWithTag("screenIconMark").assertIsDisplayed()
        compose.onNodeWithText("HOME").assertIsDisplayed()
    }

    @Test
    fun `a FunctionId with no icon is a dash`() {
        compose.setContent { MaterialTheme { ScreenIconTile(238) } }
        compose.onNodeWithTag("screenIconMark").assertIsDisplayed()
        compose.onNodeWithText("–").assertIsDisplayed()
    }

    @Test
    fun `the picker lists the icons with their pictures and descriptions, and picks one`() {
        var picked = -1
        compose.setContent { MaterialTheme { ScreenIconPicker(current = 0, onPick = { picked = it }, onDismiss = {}) } }
        // "No icon" is the one tile without a picture.
        // (A choice is one button, so its tile is found in the unmerged tree.)
        compose.onAllNodesWithTag("screenIconMark", useUnmergedTree = true).assertCountEquals(1)
        compose.onAllNodesWithTag("screenIconPicture", useUnmergedTree = true).assertCountEquals(ScreenIcons.ALL.size)
        compose.onNodeWithText("Search icons").performTextInput("house")
        compose.onAllNodesWithTag("screenIconPicture", useUnmergedTree = true).assertCountEquals(1)
        compose.onNodeWithText("House (195)").performScrollTo().assertIsDisplayed().performClick()
        compose.runOnIdle { assertEquals(195, picked) }
    }
}
