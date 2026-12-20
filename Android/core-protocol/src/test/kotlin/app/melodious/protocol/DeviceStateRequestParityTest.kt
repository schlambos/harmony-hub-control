package app.melodious.protocol

import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.rest.CodexHubRestClient
import com.sun.net.httpserver.HttpServer
import java.net.InetSocketAddress
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * #307: Android must ask and tell the hub's tracked device input exactly the way
 * codex_webui parses it: `GET /api/device-state` for what the hub believes, and
 * `POST /api/device-state` with a numeric deviceId, the state "Input" and the
 * name of an input. These exercise the real REST client against a local HTTP
 * stub; the hub's own parser is checked by tools/device-state-test.
 */
class DeviceStateRequestParityTest {
    private class Stub {
        val requests: MutableList<Triple<String, String, String>> = mutableListOf()
        var tracked = """{"12345678":"HDMI 2","87654321":null}"""
        private val server = HttpServer.create(InetSocketAddress("127.0.0.1", 0), 0)

        fun start(): Stub {
            server.createContext("/") { exchange ->
                val body = exchange.requestBody.bufferedReader().readText()
                requests += Triple(exchange.requestMethod, exchange.requestURI.path, body)
                val response = when (exchange.requestURI.path) {
                    "/api/device-state" -> if (exchange.requestMethod == "GET") {
                        """{"ok":true,"localOnly":true,"trackedInputs":$tracked}"""
                    } else {
                        """{"ok":true,"localOnly":true,"deviceId":"12345678","state":"Input","value":"HDMI 2","sent":false}"""
                    }
                    else -> """{"ok":true}"""
                }
                exchange.sendResponseHeaders(200, response.toByteArray().size.toLong())
                exchange.responseBody.use { it.write(response.toByteArray()) }
            }
            server.start()
            return this
        }

        val endpoint: HubEndpoint
            get() = HubEndpoint(name = "stub", host = "127.0.0.1", webUiPort = server.address.port)

        fun stop() = server.stop(0)
    }

    @Test
    fun `the correction posts the three fields the hub parses`() = runBlocking {
        val stub = Stub().start()
        try {
            val client = CodexHubRestClient()
            val reply = client.setTrackedState(stub.endpoint, "12345678", "HDMI 2")
            assertTrue(reply["ok"]?.jsonPrimitive?.content == "true")

            val (method, path, body) = stub.requests.last()
            assertEquals("POST", method)
            assertEquals("/api/device-state", path)
            val json = Json.parseToJsonElement(body).jsonObject
            assertEquals(setOf("deviceId", "state", "value"), json.keys)
            assertEquals("12345678", json["deviceId"]?.jsonPrimitive?.content)
            assertEquals("Input", json["state"]?.jsonPrimitive?.content)
            assertEquals("HDMI 2", json["value"]?.jsonPrimitive?.content)
        } finally {
            stub.stop()
        }
    }

    @Test
    fun `the read answers with what the hub believes`() = runBlocking {
        val stub = Stub().start()
        try {
            val client = CodexHubRestClient()
            val tracked = client.getDeviceState(stub.endpoint)
            assertEquals("HDMI 2", tracked["12345678"])
            assertTrue(tracked.containsKey("87654321"))
            assertNull(tracked["87654321"])
            assertEquals("GET", stub.requests.last().first)
            assertEquals("/api/device-state", stub.requests.last().second)
        } finally {
            stub.stop()
        }
    }

    @Test
    fun `an older hub without the route answers with nothing`() = runBlocking {
        val stub = Stub().start()
        try {
            stub.tracked = "{}"
            val client = CodexHubRestClient()
            assertEquals(emptyMap<String, String?>(), client.getDeviceState(stub.endpoint))
        } finally {
            stub.stop()
        }
    }

    @Test
    fun `a hub that answers without trackedInputs is not a crash`() = runBlocking {
        val stub = Stub().start()
        try {
            stub.tracked = "null"
            val client = CodexHubRestClient()
            assertEquals(emptyMap<String, String?>(), client.getDeviceState(stub.endpoint))
        } finally {
            stub.stop()
        }
    }
}
