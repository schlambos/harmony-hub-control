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

    @Test fun cradleSequenceInOrderThenWhatIfNot() {
        val seq = ScreenRemotePairingHelp.cradleSequence
        assertEquals(4, seq.size)
        assertTrue(seq[0].contains("Menu and Mute"))
        assertTrue(seq[1].contains("Lift the remote off"))
        assertTrue(seq[2].contains("Set it back on the cradle"))
        assertEquals(seq, ScreenRemotePairingHelp.steps.take(4))
        assertEquals(6, ScreenRemotePairingHelp.steps.size)
    }

    @Test fun accountConflictTriesTheCradleBeforeAFactoryReset() {
        val conflict = ScreenRemotePairingHelp.steps.last()
        assertTrue(conflict.indexOf("Lift it off") in 0 until conflict.indexOf("factory-reset"))
    }

    @Test fun stepsCoverAccountConflictAndRemoteFirmware() {
        val all = ScreenRemotePairingHelp.steps.joinToString(" ")
        assertTrue(all.contains("An account conflict between your Harmony Remote and hub has been detected"))
        assertTrue(all.contains("Melodious does not update remote firmware"))
    }
}
