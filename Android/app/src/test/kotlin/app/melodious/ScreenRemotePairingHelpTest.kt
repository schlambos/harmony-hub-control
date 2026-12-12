package app.melodious

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ScreenRemotePairingHelpTest {
    @Test fun stepsCoverChargerRestartAndFactoryReset() {
        val all = ScreenRemotePairingHelp.steps.joinToString(" ")
        assertTrue(all.contains("cradle"))
        assertTrue(all.contains("15 seconds"))
        assertTrue(all.contains("Off and Menu"))
        assertTrue(all.contains("Menu and Mute"))
        assertTrue(ScreenRemotePairingHelp.steps.size >= 4)
    }

    @Test fun summaryMentionsPairingKeysAndCradle() {
        assertTrue(ScreenRemotePairingHelp.SUMMARY.contains("Menu + Mute"))
        assertTrue(ScreenRemotePairingHelp.SUMMARY.contains("cradle"))
    }

    @Test fun fourStepsInOrder() {
        assertEquals(4, ScreenRemotePairingHelp.steps.size)
    }

    @Test fun stepsCoverAccountConflictAndRemoteFirmware() {
        val all = ScreenRemotePairingHelp.steps.joinToString(" ")
        assertTrue(all.contains("An account conflict between your Harmony Remote and hub has been detected"))
        assertTrue(all.contains("Melodious does not update remote firmware"))
    }
}
