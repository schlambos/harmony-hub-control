package app.melodious.protocol

import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.rest.CodexHubRestClient
import com.sun.net.httpserver.HttpServer
import java.net.InetSocketAddress
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.TimeUnit
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.jsonPrimitive
import okhttp3.OkHttpClient
import org.junit.Assert.assertEquals
import org.junit.Test

class ActivityRunTest {
    @Test
    fun `Off accepts a hub reply after the ordinary REST read deadline`() = runBlocking {
        val requests = ConcurrentLinkedQueue<String>()
        val server = HttpServer.create(InetSocketAddress("127.0.0.1", 0), 0)
        server.createContext("/api/activity-run") { exchange ->
            requests.add(exchange.requestBody.bufferedReader().use { it.readText() })
            // Scale down the ordinary deadline. The hub may have already started
            // processing Off while its HBus acknowledgement is still pending.
            Thread.sleep(300)
            val result = """{"ok":true,"activityId":"-1"}""".toByteArray()
            exchange.sendResponseHeaders(200, result.size.toLong())
            exchange.responseBody.use { it.write(result) }
        }
        server.start()
        try {
            val http = OkHttpClient.Builder().readTimeout(100, TimeUnit.MILLISECONDS).build()
            val client = CodexHubRestClient(http)
            val endpoint = HubEndpoint(name = "stub", host = "127.0.0.1", webUiPort = server.address.port)
            val response = client.powerOff(endpoint)
            assertEquals(true, response["ok"]?.jsonPrimitive?.booleanOrNull)
            assertEquals(listOf("activityId=-1"), requests.toList())
        } finally {
            server.stop(0)
        }
    }
}
