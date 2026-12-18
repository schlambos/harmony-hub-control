package app.melodious.protocol.rest

import app.melodious.protocol.model.HubEndpoint
import com.sun.net.httpserver.HttpServer
import java.net.InetSocketAddress
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.jsonPrimitive
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class IrSendFailureTest {
    private fun withIrSendStub(responseJson: String, block: suspend (CodexHubRestClient, HubEndpoint) -> Unit) {
        val server = HttpServer.create(InetSocketAddress("127.0.0.1", 0), 0)
        server.createContext("/api/ir-send") { exchange ->
            exchange.requestBody.use { it.readBytes() }
            val bytes = responseJson.toByteArray(Charsets.UTF_8)
            exchange.sendResponseHeaders(200, bytes.size.toLong())
            exchange.responseBody.use { it.write(bytes) }
        }
        server.start()
        try {
            val client = CodexHubRestClient()
            val endpoint = HubEndpoint(name = "stub", host = "127.0.0.1", webUiPort = server.address.port)
            runBlocking { block(client, endpoint) }
        } finally {
            server.stop(0)
        }
    }

    @Test
    fun `sent false with bluetooth problem throws plain-language message`() {
        val body = """
            {
              "ok": true,
              "deviceId": "201",
              "command": "Home",
              "sent": false,
              "engineCode": 506,
              "needsPairing": {"deviceId": "201", "kind": "bluetooth", "reason": "bt-not-connected"},
              "reply": "{\"cmd\":\"harmony.engine?holdaction\",\"code\":506,\"msg\":\"Bluetooth connection timeout\"}"
            }
        """.trimIndent()
        withIrSendStub(body) { client, endpoint ->
            val err = assertThrows(HubApiException::class.java) {
                runBlocking { client.irSend(endpoint, "201", "Home") }
            }
            val msg = err.message.orEmpty()
            assertTrue("Expected Bluetooth guidance, got: $msg", msg.contains("Bluetooth", ignoreCase = true))
            assertTrue("Expected recovery guidance, got: $msg", msg.contains("pair", ignoreCase = true) || msg.contains("range", ignoreCase = true))
        }
    }

    @Test
    fun `sent false with bt-keyboard problem throws bluetooth keyboard guidance`() {
        val body = """
            {
              "ok": true,
              "deviceId": "301",
              "command": "Home",
              "sent": false,
              "needsPairing": {"deviceId": "301", "kind": "bt-keyboard", "reason": "bt-not-connected"},
              "reply": "Bluetooth target could not be connected before sending the command."
            }
        """.trimIndent()
        withIrSendStub(body) { client, endpoint ->
            val err = assertThrows(HubApiException::class.java) {
                runBlocking { client.irSend(endpoint, "301", "Home") }
            }
            val msg = err.message.orEmpty()
            assertTrue("Expected Bluetooth guidance, got: $msg", msg.contains("Bluetooth", ignoreCase = true))
            assertTrue("Expected Bluetooth keyboard guidance, got: $msg", msg.contains("Bluetooth keyboard", ignoreCase = true))
        }
    }

    @Test
    fun `sent false with ip-register problem throws re-pairing guidance`() {
        val body = """
            {
              "ok": true,
              "deviceId": "101",
              "command": "VolumeUp",
              "sent": false,
              "engineCode": 403,
              "needsPairing": {"deviceId": "101", "kind": "ip-register", "reason": "ip-reauth"},
              "reply": "{\"cmd\":\"harmony.engine?holdaction\",\"code\":403,\"msg\":\"Request Forbidden Reauthentication Required\"}"
            }
        """.trimIndent()
        withIrSendStub(body) { client, endpoint ->
            val err = assertThrows(HubApiException::class.java) {
                runBlocking { client.irSend(endpoint, "101", "VolumeUp") }
            }
            val msg = err.message.orEmpty()
            assertTrue("Expected pairing guidance, got: $msg", msg.contains("pair", ignoreCase = true))
            assertTrue("Expected refusal context, got: $msg", msg.contains("accepts commands", ignoreCase = true) || msg.contains("hub", ignoreCase = true))
        }
    }

    @Test
    fun `sent false with only a reply throws trimmed reply text`() {
        val body = """{"ok":true,"deviceId":"101","command":"Guide","sent":false,"reply":"  Device refused command  \n"}"""
        withIrSendStub(body) { client, endpoint ->
            val err = assertThrows(HubApiException::class.java) {
                runBlocking { client.irSend(endpoint, "101", "Guide") }
            }
            assertEquals("Device refused command", err.message)
        }
    }

    @Test
    fun `sent false with empty reply throws fallback message`() {
        val body = """{"ok":true,"deviceId":"101","command":"Guide","sent":false,"reply":"   "}"""
        withIrSendStub(body) { client, endpoint ->
            val err = assertThrows(HubApiException::class.java) {
                runBlocking { client.irSend(endpoint, "101", "Guide") }
            }
            assertEquals("the hub did not send it", err.message)
        }
    }

    @Test
    fun `sent false with missing or null reply throws fallback message`() {
        withIrSendStub("""{"ok":true,"deviceId":"101","command":"Guide","sent":false,"reply":null}""") { client, endpoint ->
            val err = assertThrows(HubApiException::class.java) {
                runBlocking { client.irSend(endpoint, "101", "Guide") }
            }
            assertEquals("the hub did not send it", err.message)
        }
        withIrSendStub("""{"ok":true,"deviceId":"101","command":"Guide","sent":false}""") { client, endpoint ->
            val err = assertThrows(HubApiException::class.java) {
                runBlocking { client.irSend(endpoint, "101", "Guide") }
            }
            assertEquals("the hub did not send it", err.message)
        }
    }

    @Test
    fun `sent true succeeds`() {
        val body = """{"ok":true,"deviceId":"101","command":"VolumeUp","sent":true,"reply":"{\"code\":200}"}"""
        withIrSendStub(body) { client, endpoint ->
            val res = client.irSend(endpoint, "101", "VolumeUp")
            assertEquals(true, res["sent"]?.jsonPrimitive?.booleanOrNull)
        }
    }

    @Test
    fun `missing sent member succeeds for older hubs`() {
        val body = """{"ok":true,"deviceId":"101","command":"VolumeUp","reply":"{\"code\":200}"}"""
        withIrSendStub(body) { client, endpoint ->
            val res = client.irSend(endpoint, "101", "VolumeUp")
            assertEquals(true, res["ok"]?.jsonPrimitive?.booleanOrNull)
        }
    }
}
