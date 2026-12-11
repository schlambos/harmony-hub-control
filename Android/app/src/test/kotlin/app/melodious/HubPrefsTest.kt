package app.melodious

import android.content.Context
import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.update.LatestRelease
import app.melodious.system.HubPrefs
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class HubPrefsTest {
    private fun prefs(): HubPrefs = HubPrefs(RuntimeEnvironment.getApplication())

    @Test fun startsEmpty() {
        val prefs = prefs()
        assertTrue(prefs.savedHubs().isEmpty())
        assertNull(prefs.activeHub())
        assertNull(prefs.savedEndpoint())
    }

    @Test fun releaseCandidatesAreOffByDefaultAndSwitchBetweenCachedPicks() {
        val prefs = prefs()
        val stable = LatestRelease("2.5.0", "v2.5.0", "https://github.com/stable")
        val candidate = LatestRelease("2.6.0-rc1", "v2.6.0-rc1", "https://github.com/candidate", prerelease = true)
        prefs.saveUpdatePicks("etag", 42, stable, stable, candidate, candidate)
        assertFalse(prefs.updateReleaseCandidates)
        assertEquals(stable, prefs.updateLatestApp)
        assertEquals(stable, prefs.updateLatestHub)

        prefs.updateReleaseCandidates = true
        val reopened = prefs()
        assertTrue(reopened.updateReleaseCandidates)
        assertEquals(candidate, reopened.updateLatestApp)
        assertEquals(candidate, reopened.updateLatestHub)

        reopened.updateReleaseCandidates = false
        assertEquals(stable, reopened.updateLatestApp)
        assertEquals(stable, reopened.updateLatestHub)
        assertEquals("etag", reopened.updateEtag)
    }

    @Test fun rememberHubNamesActivatesAndSwitches() {
        val prefs = prefs()
        val first = prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.20"))
        assertTrue(first.name.matches(Regex("^[a-z]+_[a-z]+$")))
        val second = prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.30"))
        assertNotEquals(first.name, second.name)
        assertEquals(2, prefs.savedHubs().size)
        assertEquals(second.id, prefs.activeHub()?.id)
        assertEquals("10.0.0.30", prefs.savedEndpoint()?.host)
        prefs.setActiveHub(first.id)
        assertEquals("10.0.0.20", prefs.savedEndpoint()?.host)
    }

    @Test fun explicitNamesMustBeUnique() {
        val prefs = prefs()
        prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.20"), name = "Living Room")
        try {
            prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.30"), name = "living room")
            fail("expected duplicate name to fail")
        } catch (_: IllegalArgumentException) {
        }
        assertEquals(1, prefs.savedHubs().size)
    }

    @Test fun saveEndpointKeepsWorkingOnTheActiveHub() {
        val prefs = prefs()
        // The tile and widget write through the old API: it adds and activates.
        prefs.saveEndpoint(HubEndpoint(name = "Hub", host = "10.0.0.20", basicAuthHeader = "Basic A"))
        assertEquals("10.0.0.20", prefs.savedEndpoint()?.host)
        assertEquals("Basic A", prefs.savedEndpoint()?.basicAuthHeader)
        val id = prefs.activeHub()?.id
        assertNotNull(id)
        // Saving the same hub again updates it without duplicating or renaming.
        prefs.saveEndpoint(HubEndpoint(name = "Hub", host = "10.0.0.20", basicAuthHeader = "Basic A2"))
        assertEquals(1, prefs.savedHubs().size)
        assertEquals(id, prefs.activeHub()?.id)
        assertEquals("Basic A2", prefs.savedEndpoint()?.basicAuthHeader)
    }

    @Test fun eachHubKeepsItsOwnSignIn() {
        val prefs = prefs()
        val a = prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.21", basicAuthHeader = "Basic A"))
        val b = prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.22", basicAuthHeader = "Basic B"))
        prefs.setActiveHub(a.id)
        assertEquals("Basic A", prefs.savedEndpoint()?.basicAuthHeader)
        prefs.setActiveHub(b.id)
        assertEquals("Basic B", prefs.savedEndpoint()?.basicAuthHeader)
        prefs.removeHub(a.id)
        assertEquals(1, prefs.savedHubs().size)
        assertEquals("Basic B", prefs.savedHubs().single().basicAuthHeader)
    }

    @Test fun renameSticksAndStaysUnique() {
        val prefs = prefs()
        val a = prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.20"))
        val b = prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.30"))
        assertEquals("Living Room", prefs.renameHub(a.id, "Living Room")?.name)
        assertEquals("Living Room", prefs.savedHubs().first { it.id == a.id }.name)
        try {
            prefs.renameHub(b.id, "living room")
            fail("expected duplicate rename to fail")
        } catch (_: IllegalArgumentException) {
        }
        try {
            prefs.renameHub(b.id, "   ")
            fail("expected blank rename to fail")
        } catch (_: IllegalArgumentException) {
        }
        assertNull(prefs.renameHub("missing", "Kitchen"))
        assertNull(prefs.setActiveHub("missing"))
        assertNull(prefs.removeHub("missing"))
    }

    @Test fun removingTheActiveHubFallsBackAndEmptyingClears() {
        val prefs = prefs()
        val a = prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.20"))
        val b = prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.30"))
        assertEquals(b.id, prefs.activeHub()?.id)
        prefs.removeHub(b.id)
        assertEquals(a.id, prefs.activeHub()?.id)
        assertEquals("10.0.0.20", prefs.savedEndpoint()?.host)
        prefs.removeHub(a.id)
        assertTrue(prefs.savedHubs().isEmpty())
        assertNull(prefs.activeHub())
        assertNull(prefs.savedEndpoint())
    }

    @Test fun hubIdRecognisesAHubAtANewAddress() {
        val prefs = prefs()
        val first = prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.20", hubId = "HUB-A"))
        val moved = prefs.rememberHub(
            HubEndpoint(name = "Hub", host = "10.0.0.77", hubId = "HUB-A"),
            activate = false,
        )
        assertEquals(first.id, moved.id)
        assertEquals("10.0.0.77", moved.host)
        assertEquals(1, prefs.savedHubs().size)
    }

    @Test fun legacySingleEndpointMigratesToOneNamedHub() {
        val context: Context = RuntimeEnvironment.getApplication()
        context.getSharedPreferences("melodious_prefs", Context.MODE_PRIVATE).edit()
            .putString("saved_hub_host", "10.0.0.20")
            .putInt("saved_hub_port", 8080)
            .putString("saved_hub_id", "HUB-A")
            .putString("saved_hub_auth", "Basic A")
            .apply()
        val prefs = prefs()
        val hubs = prefs.savedHubs()
        assertEquals(1, hubs.size)
        assertEquals("10.0.0.20", hubs[0].host)
        assertEquals(8080, hubs[0].port)
        assertEquals("HUB-A", hubs[0].hubId)
        assertEquals("Basic A", hubs[0].basicAuthHeader)
        assertTrue(hubs[0].name.matches(Regex("^[a-z]+_[a-z]+$")))
        assertEquals(hubs[0].id, prefs.activeHub()?.id)
        assertEquals("10.0.0.20", prefs.savedEndpoint()?.host)
    }

    @Test fun oldKeysKeepPointingAtTheActiveHub() {
        val context: Context = RuntimeEnvironment.getApplication()
        val prefs = prefs()
        prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.20"))
        prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.30"))
        val raw = context.getSharedPreferences("melodious_prefs", Context.MODE_PRIVATE)
        assertEquals("10.0.0.30", raw.getString("saved_hub_host", null))
        prefs.setActiveHub(prefs.savedHubs().first { it.host == "10.0.0.20" }.id)
        assertEquals("10.0.0.20", raw.getString("saved_hub_host", null))
        // The tile reads savedEndpoint(), which follows the active hub.
        assertEquals("10.0.0.20", prefs.savedEndpoint()?.host)
    }

    @Test fun suggestedNamesAreUnused() {
        val prefs = prefs()
        val suggestion = prefs.suggestHubName()
        assertTrue(suggestion.matches(Regex("^[a-z]+_[a-z]+$")))
        prefs.rememberHub(HubEndpoint(name = "Hub", host = "10.0.0.20"), name = suggestion)
        assertNotEquals(suggestion, prefs.suggestHubName())
    }
}
