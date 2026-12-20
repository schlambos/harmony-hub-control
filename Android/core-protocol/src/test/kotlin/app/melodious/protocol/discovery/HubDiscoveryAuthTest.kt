package app.melodious.protocol.discovery

import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.model.isSameHubAs
import app.melodious.protocol.model.withSavedHubSettings
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.BufferedReader
import java.io.InputStreamReader
import java.net.ServerSocket
import kotlin.concurrent.thread

/**
 * Credential isolation for hub discovery and connects.
 *
 * A saved credential may only ever travel to the exact hub it was saved for.
 * Hub B's header must never appear on a probe or request to hub A.
 */
class HubDiscoveryAuthTest {

    private class RecordingServer(private val status: Int = 200, private val body: String = """{"firmware":"4.15.600"}""") {
        private val server = ServerSocket(0)
        val port get() = server.localPort
        val authHeaders = mutableListOf<String?>()

        init {
            thread(isDaemon = true) {
                repeat(8) {
                    runCatching {
                        server.accept().use { socket ->
                            val reader = BufferedReader(InputStreamReader(socket.getInputStream(), Charsets.ISO_8859_1))
                            reader.readLine()
                            var auth: String? = null
                            while (true) {
                                val line = reader.readLine() ?: break
                                if (line.isEmpty()) break
                                val i = line.indexOf(':')
                                if (i > 0 && line.substring(0, i).trim().equals("Authorization", true)) {
                                    auth = line.substring(i + 1).trim()
                                }
                            }
                            synchronized(authHeaders) { authHeaders += auth }
                            val bytes = body.toByteArray()
                            socket.getOutputStream().apply {
                                write("HTTP/1.1 $status X\r\nContent-Type: application/json\r\nContent-Length: ${bytes.size}\r\nConnection: close\r\n\r\n".toByteArray())
                                write(bytes)
                                flush()
                            }
                        }
                    }
                }
                server.close()
            }
        }

        fun headers(): List<String?> = synchronized(authHeaders) { authHeaders.toList() }
        fun close() = runCatching { server.close() }
    }

    private val hubA = HubEndpoint(
        name = "Hub A",
        host = "127.0.0.1",
        webUiPort = 18081,
        hubId = "hub-a",
        basicAuthHeader = "Basic HUB_A_SECRET",
    )
    private val hubB = HubEndpoint(
        name = "Hub B",
        host = "127.0.0.1",
        webUiPort = 18082,
        hubId = "hub-b",
        basicAuthHeader = "Basic HUB_B_SECRET",
    )

    @Test
    fun savedSettingsOnlyApplyToTheSameHub() {
        val candidateA = HubEndpoint(name = "Hub", host = "127.0.0.1", webUiPort = 18081)
        val candidateB = HubEndpoint(name = "Hub", host = "127.0.0.1", webUiPort = 18082)

        assertEquals("Basic HUB_A_SECRET", candidateA.withSavedHubSettings(hubA).basicAuthHeader)
        assertEquals("Basic HUB_B_SECRET", candidateB.withSavedHubSettings(hubB).basicAuthHeader)

        // A caller holding only hub B's saved settings must not give B's header to A.
        assertNull(candidateA.withSavedHubSettings(hubB).basicAuthHeader)
        assertNull(candidateB.withSavedHubSettings(hubA).basicAuthHeader)
    }

    @Test
    fun hubIdMatchesNewAddressButNeverBorrowsAnotherHubsCredentials() {
        val movedA = hubA.copy(host = "192.168.1.77", webUiPort = 8080)
        assertTrue(movedA.isSameHubAs(hubA))
        assertEquals("Basic HUB_A_SECRET", movedA.withSavedHubSettings(hubA).basicAuthHeader)
        assertNull(movedA.withSavedHubSettings(hubB).basicAuthHeader)
    }

    @Test
    fun discoveryProbesCarryOnlyTheirOwnCredential() {
        val serverA = RecordingServer()
        val serverB = RecordingServer()
        try {
            val savedA = hubA.copy(host = "127.0.0.1", webUiPort = serverA.port)
            val savedB = hubB.copy(host = "127.0.0.1", webUiPort = serverB.port)
            val discovery = HubDiscovery()

            discovery.probeForDiscovery(HubEndpoint(name = "Hub", host = "127.0.0.1", webUiPort = serverA.port), listOf(savedA, savedB))
            discovery.probeForDiscovery(HubEndpoint(name = "Hub", host = "127.0.0.1", webUiPort = serverB.port), listOf(savedA, savedB))

            assertEquals(listOf("Basic HUB_A_SECRET"), serverA.headers())
            assertEquals(listOf("Basic HUB_B_SECRET"), serverB.headers())
        } finally {
            serverA.close()
            serverB.close()
        }
    }

    @Test
    fun anotherSavedHubsCredentialNeverReachesThisHub() {
        val serverA = RecordingServer()
        try {
            val savedB = hubB.copy(host = "127.0.0.1", webUiPort = 18999)
            val discovery = HubDiscovery()
            val candidateA = HubEndpoint(name = "Hub", host = "127.0.0.1", webUiPort = serverA.port)

            // Only hub B has a saved sign-in. Hub A must be probed anonymously.
            discovery.probeForDiscovery(candidateA, listOf(savedB))

            assertEquals(listOf<String?>(null), serverA.headers())
        } finally {
            serverA.close()
        }
    }
}