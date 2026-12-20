package app.melodious.protocol.rest

import app.melodious.protocol.model.HubEndpoint
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.BufferedReader
import java.io.InputStreamReader
import java.net.ServerSocket
import kotlin.concurrent.thread

/** One-shot loopback server that keeps the request line, headers and exact body bytes. */
private class RawRestoreServer(private val status: Int, private val responseBody: String) {
    private val server = ServerSocket(0)
    val port: Int get() = server.localPort
    @Volatile var requestLine: String = ""
    @Volatile var contentType: String = ""
    @Volatile var contentLength: Int = -1
    @Volatile var body: String = ""
    @Volatile var error: Throwable? = null

    private val worker = thread(start = true) {
        try {
            server.accept().use { socket ->
                val reader = BufferedReader(InputStreamReader(socket.getInputStream(), Charsets.UTF_8))
                requestLine = reader.readLine().orEmpty()
                while (true) {
                    val line = reader.readLine() ?: break
                    if (line.isEmpty()) break
                    val lower = line.lowercase()
                    if (lower.startsWith("content-type:")) contentType = line.substringAfter(':').trim()
                    if (lower.startsWith("content-length:")) contentLength = line.substringAfter(':').trim().toInt()
                }
                val chars = CharArray(contentLength.coerceAtLeast(0))
                var read = 0
                // content-length counts bytes; the test bundle is ASCII, so chars match bytes.
                while (read < chars.size) {
                    val n = reader.read(chars, read, chars.size - read)
                    if (n < 0) break
                    read += n
                }
                body = String(chars, 0, read)
                val bytes = responseBody.toByteArray()
                val reason = if (status == 200) "OK" else "Error"
                socket.getOutputStream().apply {
                    write(
                        ("HTTP/1.1 $status $reason\r\nContent-Type: application/json\r\n" +
                            "Content-Length: ${bytes.size}\r\nConnection: close\r\n\r\n").toByteArray(),
                    )
                    write(bytes)
                    flush()
                }
            }
        } catch (t: Throwable) {
            error = t
        } finally {
            runCatching { server.close() }
        }
    }

    fun join() {
        worker.join(10_000)
        error?.let { throw AssertionError("loopback server failed", it) }
    }
}

class OwnerBundleRestoreTest {
    private fun endpoint(port: Int) = HubEndpoint(name = "test", host = "127.0.0.1", webUiPort = port)

    @Test
    fun `restoreOwnerBundle sends the bundle as the raw JSON body and reads what the hub did`() = runBlocking {
        // Larger than a form POST could carry once URL-encoded (1 MiB), and not valid to re-serialize
        // byte for byte: extra spaces and key order must reach the hub untouched.
        val padding = "x".repeat(1_200_000)
        val bundle = """{ "format":"harmony-owner-bundle-v3", "formatVersion":3, "source":{"hubId":"15390924"},""" +
            """ "files":{"DeviceList.json":"{\"DevicesWithFeatures\":[]}","pad":"$padding"} }"""
        val server = RawRestoreServer(
            200,
            """{"ok":true,"message":"Backup bundle imported.","source":"other-hub","forced":false,""" +
                """"rebootRecommended":true,"restored":["Devices, functions and protocols"],""" +
                """"skipped":["Wi-Fi (this hub keeps its own network)","Bluetooth devices (pairings do not transfer between hubs)"]}""",
        )
        val result = CodexHubRestClient().restoreOwnerBundle(endpoint(server.port), bundle, accounts = true)
        server.join()
        assertEquals("POST /api/import?target=bundle&accounts=1 HTTP/1.1", server.requestLine)
        assertTrue(server.contentType.startsWith("application/json"))
        assertEquals(bundle.toByteArray().size, server.contentLength)
        assertEquals("the body is the bundle, byte for byte", bundle, server.body)
        assertEquals("other-hub", result.source)
        assertEquals(listOf("Devices, functions and protocols"), result.restored)
        assertEquals(2, result.skipped.size)
        assertTrue(result.skipped[1].startsWith("Bluetooth devices"))
        assertTrue(result.rebootRecommended)
    }

    @Test
    fun `restoreOwnerBundle asks for devices only, and never adds the account option unasked`() = runBlocking {
        val server = RawRestoreServer(200, """{"ok":true,"message":"Devices restored.","source":"same-hub","restored":[],"skipped":[]}""")
        val result = CodexHubRestClient().restoreOwnerBundle(endpoint(server.port), "{}", devicesOnly = true, force = true)
        server.join()
        assertEquals("POST /api/import?target=bundle&force=1&only=devices HTTP/1.1", server.requestLine)
        assertFalse(server.requestLine.contains("accounts"))
        assertEquals("same-hub", result.source)
        assertFalse(result.rebootRecommended)
    }

    @Test
    fun `restoreOwnerBundle surfaces a refusal with the hub's own message`() {
        val server = RawRestoreServer(503, """{"ok":false,"error":"The hub is still starting up."}""")
        val error = assertThrows(HubApiException::class.java) {
            runBlocking { CodexHubRestClient().restoreOwnerBundle(endpoint(server.port), "{}") }
        }
        server.join()
        assertEquals(503, error.statusCode)
        assertTrue(error.message.orEmpty().contains("still starting up"))
    }

    @Test
    fun `a hub without the raw route answers 404, which callers read as the cue to use the form route`() {
        val server = RawRestoreServer(404, "not found")
        val error = assertThrows(HubApiException::class.java) {
            runBlocking { CodexHubRestClient().restoreOwnerBundle(endpoint(server.port), "{}") }
        }
        server.join()
        assertEquals(404, error.statusCode)
    }
}
