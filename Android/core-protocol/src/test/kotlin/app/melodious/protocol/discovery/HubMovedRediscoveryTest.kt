package app.melodious.protocol.discovery

import app.melodious.protocol.model.HubEndpoint
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/**
 * #563: the hub moved from Wi-Fi to USB Ethernet, so its address changed
 * (192.168.2.132 → the Ethernet lease). The saved hub must be recognised
 * again by Hub ID at the new address; two hubs must never be confused;
 * and a hub that is simply offline must not be replaced by another hub.
 */
class HubMovedRediscoveryTest {

    private fun endpoint(host: String, hubId: String = "") = HubEndpoint(
        name = "Hub ($host)",
        host = host,
        webUiPort = 8080,
        hubId = hubId,
    )

    private val discovery = HubDiscovery()

    @Test
    fun movedHubIsFoundAgainByHubIdAtItsNewAddress() {
        val saved = endpoint("192.168.2.132", hubId = "15984321")
        val candidates = listOf(
            endpoint("192.168.2.140", hubId = "20264150"),
            endpoint("192.168.2.150", hubId = "15984321"),
        )
        val moved = discovery.findMovedHub(saved, candidates)
        assertEquals("192.168.2.150", moved?.host)
    }

    @Test
    fun offlineHubIsNotReplacedByAnotherHub() {
        val saved = endpoint("192.168.2.132", hubId = "15984321")
        val candidates = listOf(endpoint("192.168.2.150", hubId = "20264150"))
        assertNull(discovery.findMovedHub(saved, candidates))
        assertNull(discovery.findMovedHub(saved, emptyList()))
    }

    @Test
    fun savedHubWithoutHubIdNeverMatchesByAddressGuessing() {
        val saved = endpoint("192.168.2.132")
        val candidates = listOf(endpoint("192.168.2.150", hubId = "15984321"))
        assertNull(discovery.findMovedHub(saved, candidates))
    }

    @Test
    fun candidateAtTheSavedAddressIsNotAMove() {
        val saved = endpoint("192.168.2.132", hubId = "15984321")
        val candidates = listOf(endpoint("192.168.2.132", hubId = "15984321"))
        assertNull(discovery.findMovedHub(saved, candidates))
    }

    @Test
    fun rediscoverReturnsNullWithoutHubIdAndNeverCallsTheFetcher() = runBlocking {
        val saved = endpoint("192.168.2.132")
        var calls = 0
        val result = discovery.rediscoverMovedHub(saved) {
            calls++
            "15984321"
        }
        assertNull(result)
        assertEquals(0, calls)
    }
}
