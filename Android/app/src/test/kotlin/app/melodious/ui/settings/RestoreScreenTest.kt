package app.melodious.ui.settings

import androidx.activity.ComponentActivity
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import app.melodious.RestoreUiState
import app.melodious.protocol.model.HubRestoreSupport
import app.melodious.protocol.model.OwnerBundleRestoreResult
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** Settings › Back up and restore: what the screen says for each kind of backup, and what it sends. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "w390dp-h2400dp")
class RestoreScreenTest {
    @get:Rule val compose = createAndroidComposeRule<ComponentActivity>()

    private val thisHub = HubRestoreSupport(rawImport = true, hubId = "15390924", signInOn = true)

    private fun bundle(hubId: String, accounts: Boolean = true) =
        """{"format":"harmony-owner-bundle-v3","formatVersion":3,"source":{"hubId":"$hubId"},"files":{""" +
            """"DeviceList.json":"{\"DevicesWithFeatures\":[]}","bt-devices.json":"{\"devices\":[]}"""" +
            (if (accounts) ""","account/preferences":"{}","account/policymgr.json":"{}"""" else "") + "}}"

    private class Calls {
        var restores = 0
        var picks = 0
        var saves = 0
    }

    /** Shows the screen over a state the callbacks update, as the ViewModel would. */
    private fun show(initial: RestoreUiState, connected: Boolean = true): Pair<Calls, () -> RestoreUiState> {
        val calls = Calls()
        var current by mutableStateOf(initial)
        compose.setContent {
            MaterialTheme {
                RestoreContent(
                    restore = current,
                    connected = connected,
                    onSaveBackup = { calls.saves++ },
                    onPickFile = { calls.picks++ },
                    onAccounts = { current = current.copy(accounts = it) },
                    onDevicesOnly = { current = current.copy(devicesOnly = it) },
                    onRestore = { calls.restores++ },
                )
            }
        }
        return calls to { current }
    }

    @Test
    fun `with no file picked it offers the two actions and no restore`() {
        val (calls, _) = show(RestoreUiState(support = thisHub))
        compose.onNodeWithText("Save a backup").assertIsEnabled().performClick()
        compose.onNodeWithText("Pick a backup file").assertIsEnabled().performClick()
        compose.onNodeWithText("Restore backup").assertDoesNotExist()
        compose.runOnIdle {
            assertEquals(1, calls.saves)
            assertEquals(1, calls.picks)
        }
    }

    @Test
    fun `a backup from this hub says so, restores everything and offers no account option`() {
        val (calls, _) = show(RestoreUiState(support = thisHub, fileName = "backup.json", bundle = bundle("15390924")))
        compose.onNodeWithText("From this hub").assertIsDisplayed()
        compose.onNodeWithText("This backup was taken on this hub", substring = true).assertIsDisplayed()
        compose.onNodeWithText("• Bluetooth devices").assertIsDisplayed()
        compose.onNodeWithText("• Logitech account files").assertIsDisplayed()
        compose.onNodeWithText("Will be skipped").assertDoesNotExist()
        compose.onNodeWithText("Also bring the Logitech account files").assertDoesNotExist()
        // Nothing is sent until the question is answered.
        compose.onNodeWithText("Restore backup").performScrollTo().assertIsEnabled().performClick()
        compose.runOnIdle { assertEquals(0, calls.restores) }
        compose.onNodeWithText("Replace this hub's setup?").assertIsDisplayed()
        compose.onNodeWithText("Restore").performClick()
        compose.runOnIdle { assertEquals(1, calls.restores) }
    }

    @Test
    fun `a backup from another hub lists what is skipped`() {
        show(RestoreUiState(support = thisHub, fileName = "other.json", bundle = bundle("99")))
        compose.onNodeWithText("From another hub").assertIsDisplayed()
        compose.onNodeWithText("different hub (99)", substring = true).assertIsDisplayed()
        compose.onNodeWithText("Will be skipped").assertIsDisplayed()
        compose.onNodeWithText("• Wi-Fi: this hub keeps its own network").assertIsDisplayed()
        compose.onNodeWithText("• Bluetooth devices: pairings do not transfer between hubs").assertIsDisplayed()
        compose.onNodeWithText("• Logitech account files (turn on the option below to bring them)").assertIsDisplayed()
    }

    @Test
    fun `the account option is off by default, and turning it on moves the account files to restored`() {
        val (_, state) = show(RestoreUiState(support = thisHub, fileName = "other.json", bundle = bundle("99")))
        compose.runOnIdle {
            assertFalse(state().accounts)
            assertFalse(state().sendAccounts)
        }
        compose.onNodeWithText("Also bring the Logitech account files").performScrollTo().assertIsDisplayed().performClick()
        compose.runOnIdle {
            assertTrue(state().accounts)
            assertTrue(state().sendAccounts)
        }
        compose.onNodeWithText("• Logitech account files (turn on the option below to bring them)").assertDoesNotExist()
        compose.onNodeWithText("• Logitech account files (this hub keeps its own id; policymgr.json comes with them)")
            .assertIsDisplayed()
    }

    @Test
    fun `the account option is not offered, and never sent, without account files or for devices only`() {
        val (_, state) = show(
            RestoreUiState(support = thisHub, fileName = "other.json", bundle = bundle("99"), accounts = true),
        )
        compose.onNodeWithText("Devices only").performScrollTo().performClick()
        compose.onNodeWithText("Also bring the Logitech account files").assertDoesNotExist()
        compose.onNodeWithText("• Devices, functions and protocols").assertIsDisplayed()
        compose.onNodeWithText("Restore devices").assertIsDisplayed()
        compose.runOnIdle {
            assertTrue(state().devicesOnly)
            assertFalse("left on from before, but not offered now", state().sendAccounts)
        }
        assertFalse(
            RestoreUiState(support = thisHub, bundle = bundle("99", accounts = false), accounts = true).sendAccounts,
        )
    }

    @Test
    fun `a file that is not a backup shows why and offers no restore`() {
        show(
            RestoreUiState(
                support = thisHub, fileName = "notes.txt", bundle = "hello",
                fileProblem = "This isn't a Melodious backup. Pick the harmony-owner-bundle.json file a backup saved.",
            ),
        )
        compose.onNodeWithText("This isn't a Melodious backup.", substring = true).assertIsDisplayed()
        compose.onNodeWithText("Pick a different file").assertIsDisplayed()
        compose.onNodeWithText("Restore backup").assertDoesNotExist()
    }

    @Test
    fun `an older hub is told to update, and the restore stays off`() {
        show(RestoreUiState(support = HubRestoreSupport(rawImport = false, hubId = ""), fileName = "b.json", bundle = bundle("99")))
        compose.onNodeWithText("too old to restore from the app", substring = true).assertIsDisplayed()
        compose.onNodeWithText("From an older backup").assertIsDisplayed()
        compose.onNodeWithText("Restore backup").performScrollTo().assertIsNotEnabled()
    }

    @Test
    fun `the result shows the hub's message, what it restored and skipped, and the restart note`() {
        show(
            RestoreUiState(
                support = thisHub, fileName = "other.json", bundle = bundle("99"),
                result = OwnerBundleRestoreResult(
                    message = "Backup bundle imported.",
                    source = "other-hub",
                    restored = listOf("Devices, functions and protocols", "Activities and button maps"),
                    skipped = listOf(
                        "Wi-Fi (this hub keeps its own network)",
                        "Bluetooth devices (pairings do not transfer between hubs)",
                    ),
                    rebootRecommended = true,
                ),
            ),
        )
        compose.onNodeWithText("Backup bundle imported.").performScrollTo().assertIsDisplayed()
        compose.onNodeWithText("• Activities and button maps").performScrollTo().assertIsDisplayed()
        compose.onNodeWithText("Skipped").performScrollTo().assertIsDisplayed()
        compose.onNodeWithText("• Wi-Fi (this hub keeps its own network)").performScrollTo().assertIsDisplayed()
        compose.onNodeWithText("• Bluetooth devices (pairings do not transfer between hubs)").performScrollTo().assertIsDisplayed()
        compose.onNodeWithText("Restart the hub to finish", substring = true).performScrollTo().assertIsDisplayed()
    }

    @Test
    fun `a result that needs no restart shows no restart note, and a refusal shows the hub's words`() {
        show(
            RestoreUiState(
                support = thisHub, fileName = "b.json", bundle = bundle("15390924"),
                error = "The hub is still starting up.",
                result = OwnerBundleRestoreResult("Devices restored.", "same-hub", emptyList(), emptyList(), false),
            ),
        )
        compose.onNodeWithText("The hub is still starting up.").performScrollTo().assertIsDisplayed()
        compose.onNodeWithText("Devices restored.").performScrollTo().assertIsDisplayed()
        compose.onNodeWithText("Restart the hub to finish", substring = true).assertDoesNotExist()
    }
}
