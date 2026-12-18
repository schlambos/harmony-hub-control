package app.melodious.protocol.rest

import app.melodious.protocol.model.HubEndpoint
import com.sun.net.httpserver.HttpServer
import java.net.InetSocketAddress
import java.util.concurrent.ConcurrentLinkedQueue
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class PluginPairingRestTest {
    private fun endpoint(server: HttpServer) =
        HubEndpoint(name = "stub", host = "127.0.0.1", webUiPort = server.address.port)

    @Test
    fun `pair start posts the generic envelope`() = runBlocking {
        val requests = ConcurrentLinkedQueue<String>()
        val server = HttpServer.create(InetSocketAddress("127.0.0.1", 0), 0)
        server.createContext("/api/plugins/v1/pair") { exchange ->
            requests.add(exchange.requestBody.bufferedReader().use { it.readText() })
            val body = """{"ok":true,"result":{"state":"searching","sessionId":"pair1"}}""".toByteArray()
            exchange.sendResponseHeaders(200, body.size.toLong())
            exchange.responseBody.use { it.write(body) }
        }
        server.start()
        try {
            val reply = CodexHubRestClient().pluginPair(
                endpoint(server), "com.melodious.wii", "start",
                buildJsonObject { put("deviceId", "wii1") },
            )
            assertEquals("pair1", (reply["result"] as JsonObject)["sessionId"].toString().trim('"'))
            val request = requests.single()
            assertTrue(request.contains("\"id\":\"com.melodious.wii\""))
            assertTrue(request.contains("\"action\":\"start\""))
            assertTrue(request.contains("\"deviceId\":\"wii1\""))
        } finally {
            server.stop(0)
        }
    }

    @Test
    fun `nested worker error keeps its plain message`() = runBlocking {
        val server = HttpServer.create(InetSocketAddress("127.0.0.1", 0), 0)
        server.createContext("/api/plugins/v1/pair") { exchange ->
            val body = """{"ok":false,"error":{"code":"busy","message":"The Bluetooth radio is busy."}}""".toByteArray()
            exchange.sendResponseHeaders(409, body.size.toLong())
            exchange.responseBody.use { it.write(body) }
        }
        server.start()
        try {
            val failure = runCatching {
                CodexHubRestClient().pluginPair(endpoint(server), "com.melodious.wii", "start", JsonObject(emptyMap()))
            }.exceptionOrNull()
            assertTrue(failure is HubApiException)
            assertEquals("The Bluetooth radio is busy.", failure?.message)
            assertEquals(409, (failure as HubApiException).statusCode)
        } finally {
            server.stop(0)
        }
    }
}
