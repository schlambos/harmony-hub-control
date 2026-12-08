package app.melodious

import app.melodious.protocol.graph.TouchScreenDraft
import app.melodious.protocol.model.ActivityWizardDraft
import app.melodious.protocol.model.BtAdapterStatus
import app.melodious.protocol.model.HubConfigSnapshot
import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.model.SystemStatusSnapshot
import app.melodious.protocol.model.WizardRoleDraft
import app.melodious.protocol.update.HubSoftware
import kotlinx.serialization.json.JsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Pure state rules for hub switching: when a switch must ask first, and what
 * a switch drops so no draft or hub data carries over to the next hub.
 */
class HubSwitchStateTest {
    private fun loadedState(): MelodiousUiState = MelodiousUiState(
        connection = HubConnection.CONNECTED,
        activeEndpoint = HubEndpoint(name = "amber_bear", host = "10.0.0.20", hubId = "HUB-A"),
        configSnapshot = HubConfigSnapshot(
            revision = "r1",
            rawRoot = JsonObject(emptyMap()),
            activityList = JsonObject(emptyMap()),
            mapList = JsonObject(emptyMap()),
            functionList = JsonObject(emptyMap()),
            deviceList = JsonObject(emptyMap()),
            activities = emptyList(),
            devices = emptyList(),
        ),
        currentActivityId = "42",
        pendingActivityId = "43",
        activityStatus = 2,
        sleepTimerEndsAtMillis = 123L,
        systemStatus = SystemStatusSnapshot(firmware = "4.15.600"),
        btAdapterStatus = BtAdapterStatus(connected = true),
        hubSoftware = HubSoftware.Known("1.3.0"),
    )

    @Test fun cleanStateNeverAsks() {
        assertFalse(shouldConfirmHubSwitch(MelodiousUiState()))
        assertFalse(shouldConfirmHubSwitch(loadedState()))
    }

    @Test fun unsavedTouchEditsAndOpenWizardAsk() {
        assertTrue(shouldConfirmHubSwitch(loadedState().copy(touchDraftDirty = true)))
        assertTrue(
            shouldConfirmHubSwitch(
                loadedState().copy(
                    wizardOpen = true,
                    wizardDraft = ActivityWizardDraft(
                        name = "Evening",
                        roles = listOf(WizardRoleDraft(roleType = "DisplayActivityRole", deviceId = "1")),
                    ),
                )
            )
        )
    }

    @Test fun switchingClearsHubDataEditorsAndDrafts() {
        val before = loadedState().copy(
            touchDraft = TouchScreenDraft(activityId = "42", buttons = emptyList(), sequences = emptyList()),
            touchDraftDirty = true,
            touchSaving = true,
            wizardOpen = true,
            wizardStep = 2,
            wizardDraft = ActivityWizardDraft(name = "Evening"),
            wizardSaving = true,
            deviceSettingsSaving = true,
            deviceScreenSaving = true,
            connectionError = "stale",
        )
        val after = before.clearedForHubSwitch()
        assertNull(after.configSnapshot)
        assertNull(after.haState)
        assertEquals("-1", after.currentActivityId)
        assertNull(after.pendingActivityId)
        assertNull(after.activityStatus)
        assertNull(after.sleepTimerEndsAtMillis)
        assertNull(after.connectionError)
        assertFalse(after.wizardOpen)
        assertEquals(0, after.wizardStep)
        assertEquals(ActivityWizardDraft(), after.wizardDraft)
        assertFalse(after.wizardSaving)
        assertNull(after.touchDraft)
        assertFalse(after.touchDraftDirty)
        assertFalse(after.touchSaving)
        assertFalse(after.deviceSettingsSaving)
        assertFalse(after.deviceScreenSaving)
        assertEquals(SystemStatusSnapshot(), after.systemStatus)
        assertEquals(BtAdapterStatus(), after.btAdapterStatus)
        assertNull(after.hubSoftware)
    }

    @Test fun switchingKeepsConnectionFieldsAndListsForTheCaller() {
        val endpoint = HubEndpoint(name = "amber_bear", host = "10.0.0.20")
        val discovered = listOf(HubEndpoint(name = "Hub", host = "10.0.0.30"))
        val before = loadedState().copy(
            connection = HubConnection.CONNECTED,
            activeEndpoint = endpoint,
            discoveredHubs = discovered,
        )
        val after = before.clearedForHubSwitch()
        assertEquals(HubConnection.CONNECTED, after.connection)
        assertEquals(endpoint, after.activeEndpoint)
        assertEquals(discovered, after.discoveredHubs)
    }
}
