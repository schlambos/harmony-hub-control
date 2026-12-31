package app.melodious.protocol

import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.rest.CodexHubRestClient
import com.sun.net.httpserver.HttpServer
import java.net.InetSocketAddress
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * #287: Android must post the same form bodies as the web Bluetooth page.
 * These exercise the real REST client against a local HTTP stub, not just
 * the pure request-body builders.
 */
class BluetoothRequestParityTest {
    private class Stub(private val inventory: String = """{"version":1,"devices":[]}""") {
        val requests: MutableList<Pair<String, Map<String, String>>> = mutableListOf()
        private val server = HttpServer.create(InetSocketAddress("127.0.0.1", 0), 0)

        fun start(): Stub {
            server.createContext("/") { exchange ->
                val body = exchange.requestBody.bufferedReader().readText()
                val fields = body.split("&")
                    .filter { it.isNotEmpty() }
                    .associate { part ->
                        val (k, v) = part.split("=", limit = 2).let { it[0] to it.getOrElse(1) { "" } }
                        java.net.URLDecoder.decode(k, "UTF-8") to java.net.URLDecoder.decode(v, "UTF-8")
                    }
                requests += exchange.requestURI.path to fields
                val response = when (exchange.requestURI.path) {
                    "/export/bluetooth" -> inventory
                    "/bt/device", "/bt/delete-device", "/bt/command", "/bt/delete-command" ->
                        "<html><div class='msg'>Saved.</div></html>"
                    else -> """{"ok":true,"action":"${fields["action"]}","responseRaw":"raw"}"""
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

    private fun fields(stub: Stub, path: String): Map<String, String> =
        stub.requests.first { it.first == path }.second

    @Test
    fun `pairing, scanning and connecting match the web`() = runBlocking {
        val stub = Stub().start()
        try {
            val client = CodexHubRestClient()
            client.btCall(stub.endpoint, action = "pairing_on", type = "btkeyboard-nexus", name = "  Living room  ")
            assertEquals(
                mapOf("action" to "pairing_on", "type" to "btkeyboard-nexus", "name" to "Living room"),
                fields(stub, "/api/bt-call"),
            )

            client.btCall(stub.endpoint, action = "pairing_off")
            assertEquals(mapOf("action" to "pairing_off"), stub.requests.last().second)

            client.btCall(stub.endpoint, action = "scan", timeoutSeconds = 99)
            assertEquals(mapOf("action" to "scan", "timeout" to "20"), stub.requests.last().second)

            client.btCall(stub.endpoint, action = "classic_scan")
            assertEquals(mapOf("action" to "classic_scan"), stub.requests.last().second)

            client.btCall(
                stub.endpoint,
                action = "connect",
                type = "fire",
                bdaddr = " aa:bb:cc:dd:ee:ff ",
                pin = "0000",
            )
            assertEquals(
                mapOf(
                    "action" to "connect",
                    "type" to "fire",
                    "bdaddr" to "AA:BB:CC:DD:EE:FF",
                    "pin" to "0000",
                ),
                stub.requests.last().second,
            )

            client.btCall(stub.endpoint, action = "disconnect", type = "ps3", bdaddr = "AA:BB:CC:DD:EE:FF")
            assertEquals(
                mapOf("action" to "disconnect", "type" to "ps3", "bdaddr" to "AA:BB:CC:DD:EE:FF"),
                stub.requests.last().second,
            )
        } finally {
            stub.stop()
        }
    }

    @Test
    fun `reports, saved targets and commands match the web`() = runBlocking {
        val stub = Stub().start()
        try {
            val client = CodexHubRestClient()
            client.btCall(stub.endpoint, action = "report", type = "btkeyboard", code = "achome", gapMs = 9999)
            assertEquals(
                mapOf("action" to "report", "type" to "btkeyboard", "code" to "achome", "gapMs" to "5000"),
                stub.requests.last().second,
            )

            val msg = client.saveBtDevice(stub.endpoint, " Living room TV ", "wii", " aa:bb:cc:dd:ee:ff ")
            assertEquals("Saved.", msg)
            assertEquals(
                mapOf("name" to "Living room TV", "type" to "wii", "bdaddr" to "AA:BB:CC:DD:EE:FF", "pressMs" to "5"),
                fields(stub, "/bt/device"),
            )

            client.saveBtDevice(stub.endpoint, "Projector", "btkeyboard", "AA:BB:CC:DD:EE:FF", pressMs = 120)
            assertEquals(
                mapOf("name" to "Projector", "type" to "btkeyboard", "bdaddr" to "AA:BB:CC:DD:EE:FF", "pressMs" to "120"),
                stub.requests.last().second,
            )

            client.saveBtCommand(stub.endpoint, "bt_1", "Open YouTube", "TEXT youtube\nKEY enter", 1)
            assertEquals(
                mapOf(
                    "deviceId" to "bt_1",
                    "name" to "Open YouTube",
                    "script" to "TEXT youtube\nKEY enter",
                    "delayMs" to "35",
                ),
                fields(stub, "/bt/command"),
            )

            client.saveBtCommand(stub.endpoint, "bt_1", "Hold OK", "select", 35, pressMs = 600)
            assertEquals(
                mapOf("deviceId" to "bt_1", "name" to "Hold OK", "script" to "select", "delayMs" to "35", "pressMs" to "600"),
                stub.requests.last().second,
            )

            client.sendSavedBtCommand(stub.endpoint, "bt_1", "Open YouTube")
            assertEquals(
                mapOf("deviceId" to "bt_1", "command" to "Open YouTube"),
                fields(stub, "/api/bt-saved-command"),
            )

            client.setBtHarmonyDevice(stub.endpoint, "bt_1", publish = true)
            assertEquals(
                mapOf("deviceId" to "bt_1", "publish" to "1"),
                fields(stub, "/api/bt-harmony-device"),
            )

            client.deleteBtCommand(stub.endpoint, "bt_1", "Open YouTube")
            assertEquals(
                mapOf("deviceId" to "bt_1", "command" to "Open YouTube"),
                fields(stub, "/bt/delete-command"),
            )

            client.deleteBtDevice(stub.endpoint, "bt_1")
            assertEquals(mapOf("deviceId" to "bt_1"), fields(stub, "/bt/delete-device"))
        } finally {
            stub.stop()
        }
    }

    @Test
    fun `default pairing name is not the app name`() = runBlocking {
        val stub = Stub().start()
        try {
            val client = CodexHubRestClient()
            client.btCall(stub.endpoint, action = "pairing_on", name = null)
            val fields = stub.requests.last().second
            assertEquals("btkeyboard", fields["type"])
            assertFalse(fields["name"] == "Melodious Keyboard")
            assertTrue(fields["name"] == "Harmony Keyboard" || fields["name"] == null)
        } finally {
            stub.stop()
        }
    }

    @Test
    fun `a command's press duration is read, and older commands load without one`() = runBlocking {
        val stub = Stub(
            """{"version":1,"devices":[{"id":"bt_1","name":"TV","type":"btkeyboard","commands":[""" +
                """{"name":"Hold OK","delayMs":35,"pressMs":600,"script":"select"},""" +
                """{"name":"Old","delayMs":35,"script":"KEY enter"}]}]}""",
        ).start()
        try {
            val scripts = CodexHubRestClient().getSavedBtDevices(stub.endpoint).single().scripts
            assertEquals(listOf(600, 0), scripts.map { it.pressMs })
        } finally {
            stub.stop()
        }
    }
}
