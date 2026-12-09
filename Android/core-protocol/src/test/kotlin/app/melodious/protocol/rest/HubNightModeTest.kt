package app.melodious.protocol.rest

import app.melodious.protocol.model.HubEndpoint
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.BufferedReader
import java.io.InputStreamReader
import java.net.ServerSocket
import kotlin.concurrent.thread

private fun json(text: String) = Json.parseToJsonElement(text).jsonObject

/** Answers each connection in turn from [routes] (request line prefix to status and body) and records the requests. */
private class RoutedServer(private val routes: List<Triple<String, Int, String>>) {
    private val server = ServerSocket(0)
    val port: Int get() = server.localPort
    val requests = java.util.concurrent.CopyOnWriteArrayList<Pair<String, String>>()

    private val worker = thread(start = true) {
        try {
            while (requests.size < routes.size) {
                server.accept().use { socket ->
                    val reader = BufferedReader(InputStreamReader(socket.getInputStream(), Charsets.ISO_8859_1))
                    val line = reader.readLine() ?: ""
                    var length = 0
                    while (true) {
                        val header = reader.readLine() ?: break
                        if (header.isEmpty()) break
                        if (header.lowercase().startsWith("content-length:")) length = header.substring(15).trim().toInt()
                    }
                    val chars = CharArray(length)
                    var read = 0
                    while (read < length) {
                        val n = reader.read(chars, read, length - read)
                        if (n < 0) break
                        read += n
                    }
                    requests.add(line to String(chars, 0, read))
                    val route = routes.firstOrNull { line.startsWith(it.first) }
                    val status = route?.second ?: 404
                    val body = route?.third ?: """{"ok":false,"error":"not found"}"""
                    val reason = when (status) { 200 -> "OK"; 409 -> "Conflict"; else -> "Not Found" }
                    socket.getOutputStream().apply {
                        write(
                            ("HTTP/1.1 $status $reason\r\nContent-Type: application/json\r\n" +
                                "Content-Length: ${body.toByteArray().size}\r\nConnection: close\r\n\r\n")
                                .toByteArray(Charsets.ISO_8859_1)
                        )
                        write(body.toByteArray())
                        flush()
                    }
                }
            }
        } catch (_: Throwable) {
        } finally {
            runCatching { server.close() }
        }
    }

    fun finish() {
        runCatching { server.close() }
        worker.join(5_000)
    }
}

class HubNightModeTest {

    @Test
    fun `a hub lists night mode only when its kernel has the light driver`() {
        assertTrue(hubSupportsNightMode(json("""{"features":["activity-save","night-mode"]}""")))
        assertFalse(hubSupportsNightMode(json("""{"features":["activity-save","switch2-wake"]}""")))
        assertFalse(hubSupportsNightMode(json("""{"features":[]}""")))
        assertFalse(hubSupportsNightMode(json("""{"version":"2.5.0"}""")))
        assertFalse(hubSupportsNightMode(null))
        // a number or a nested value is not the feature name
        assertFalse(hubSupportsNightMode(json("""{"features":[1,{"night-mode":true}]}""")))
    }

    @Test
    fun `the hub's answer is read, and anything unsure is unsupported`() {
        assertEquals(HubNightMode(true, true), parseHubNightMode(json("""{"ok":true,"supported":true,"enabled":true}""")))
        assertEquals(HubNightMode(true, false), parseHubNightMode(json("""{"ok":true,"supported":true,"enabled":false}""")))
        assertEquals(HubNightMode.Unsupported, parseHubNightMode(json("""{"ok":true,"supported":false,"enabled":true}""")))
        assertEquals(HubNightMode.Unsupported, parseHubNightMode(json("""{"ok":true}""")))
        assertEquals(HubNightMode.Unsupported, parseHubNightMode(json("""{"supported":"true","enabled":"true"}""")))
        assertEquals(HubNightMode.Unsupported, parseHubNightMode(null))
    }

    @Test
    fun `Find my hub uses the bypass only on a hub that advertises night mode`() {
        assertEquals("find", findHubLedAction(HubNightMode(true, false)))
        assertEquals("find", findHubLedAction(HubNightMode(true, true)))
        // the stock kernel, an older hub (it refuses the name find), and a hub we haven't asked
        assertEquals("pairing_start", findHubLedAction(HubNightMode.Unsupported))
        assertEquals("pairing_start", findHubLedAction(null))
    }

    @Test
    fun `getHubNightMode asks the version first and reads the switch only on a supporting hub`() = runBlocking {
        val server = RoutedServer(
            listOf(
                Triple("GET /api/version", 200, """{"ok":true,"features":["night-mode"]}"""),
                Triple("GET /api/night-mode", 200, """{"ok":true,"supported":true,"enabled":true,"findSupported":true}"""),
            )
        )
        val endpoint = HubEndpoint(name = "test", host = "127.0.0.1", webUiPort = server.port)
        val state = CodexHubRestClient().getHubNightMode(endpoint)
        server.finish()
        assertEquals(HubNightMode(true, true), state)
        assertEquals(listOf("GET /api/version", "GET /api/night-mode"), server.requests.map { it.first.substringBefore(" HTTP") })
    }

    @Test
    fun `a hub without the feature is unsupported and the night-mode route is never asked`() = runBlocking {
        val server = RoutedServer(listOf(Triple("GET /api/version", 200, """{"ok":true,"features":["activity-save"]}""")))
        val endpoint = HubEndpoint(name = "test", host = "127.0.0.1", webUiPort = server.port)
        val state = CodexHubRestClient().getHubNightMode(endpoint)
        server.finish()
        assertEquals(HubNightMode.Unsupported, state)
        assertEquals(1, server.requests.size)
    }

    @Test
    fun `a hub older than the version route is unsupported`() = runBlocking {
        val server = RoutedServer(listOf(Triple("GET /api/version", 404, """{"ok":false}""")))
        val endpoint = HubEndpoint(name = "test", host = "127.0.0.1", webUiPort = server.port)
        val state = CodexHubRestClient().getHubNightMode(endpoint)
        server.finish()
        assertEquals(HubNightMode.Unsupported, state)
    }

    @Test
    fun `a hub that can't be reached is unknown, not unsupported`() = runBlocking {
        val closed = ServerSocket(0).use { it.localPort }
        val endpoint = HubEndpoint(name = "test", host = "127.0.0.1", webUiPort = closed)
        assertNull(CodexHubRestClient().getHubNightMode(endpoint))
    }

    @Test
    fun `setHubNightMode posts the switch as JSON and returns the hub's state`() = runBlocking {
        val server = RoutedServer(
            listOf(Triple("POST /api/night-mode", 200, """{"ok":true,"supported":true,"enabled":true,"findSupported":true}"""))
        )
        val endpoint = HubEndpoint(name = "test", host = "127.0.0.1", webUiPort = server.port)
        val state = CodexHubRestClient().setHubNightMode(endpoint, true)
        server.finish()
        assertEquals(HubNightMode(true, true), state)
        val body = Json.parseToJsonElement(server.requests.single().second).jsonObject
        assertEquals("true", body["enabled"]?.jsonPrimitive?.content)
    }

    @Test
    fun `a refused change is an error the app shows`() = runBlocking {
        val server = RoutedServer(
            listOf(Triple("POST /api/night-mode", 409, """{"ok":false,"error":"Night mode needs the newer hub kernel."}"""))
        )
        val endpoint = HubEndpoint(name = "test", host = "127.0.0.1", webUiPort = server.port)
        val error = runCatching { CodexHubRestClient().setHubNightMode(endpoint, true) }.exceptionOrNull()
        server.finish()
        assertTrue(error is HubApiException)
        assertEquals(409, (error as HubApiException).statusCode)
        assertTrue(error.message!!.contains("newer hub kernel"))
    }
}
