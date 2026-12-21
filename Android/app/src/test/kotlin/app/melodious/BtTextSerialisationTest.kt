package app.melodious

import android.app.Application
import app.melodious.protocol.model.HubEndpoint
import app.melodious.system.HubPrefs
import java.io.BufferedReader
import java.io.InputStreamReader
import java.net.ServerSocket
import java.net.URLDecoder
import java.util.Collections
import kotlin.concurrent.thread
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.shadows.ShadowLooper

@RunWith(RobolectricTestRunner::class)
@org.robolectric.annotation.Config(sdk = [35])
class BtTextSerialisationTest {

    /**
     * Records every /api/bt-text post in arrival order. The first post's
     * reply is held back, so a later post can only be recorded after it
     * when the sender serialises its posts: a delete sent while a string
     * is still typing must land after the string, never inside it.
     */
    private class StubBtTextServer : AutoCloseable {
        private val server = ServerSocket(0)
        val port: Int get() = server.localPort
        @Volatile private var closed = false
        val events: MutableList<String> = Collections.synchronizedList(mutableListOf())
        val receivedTexts: MutableList<String> = Collections.synchronizedList(mutableListOf())

        private val configJson = """
            {
              "revision": "r1",
              "activityList": {"Activities": []},
              "functionList": {"FunctionMaps": []},
              "mapList": {"ButtonMaps": []},
              "deviceList": {"DevicesWithFeatures": []}
            }
        """.trimIndent()

        private val worker = thread(start = true) {
            while (!closed) {
                val socket = runCatching { server.accept() }.getOrNull() ?: break
                thread(start = true) { handle(socket) }
            }
        }

        private fun handle(socket: java.net.Socket) {
            try {
                socket.use { s ->
                    val reader = BufferedReader(InputStreamReader(s.getInputStream(), Charsets.ISO_8859_1))
                    val requestLine = reader.readLine() ?: return@use
                    val path = requestLine.split(" ").getOrNull(1)?.substringBefore("?").orEmpty()
                    var contentLength = 0
                    while (true) {
                        val line = reader.readLine() ?: break
                        if (line.isEmpty()) break
                        val colon = line.indexOf(':')
                        if (colon > 0 && line.substring(0, colon).trim().equals("content-length", ignoreCase = true)) {
                            contentLength = line.substring(colon + 1).trim().toIntOrNull() ?: 0
                        }
                    }
                    val buf = CharArray(contentLength)
                    var read = 0
                    while (read < contentLength) {
                        val n = reader.read(buf, read, contentLength - read)
                        if (n < 0) break
                        read += n
                    }
                    val bodyText = String(buf, 0, read)
                    val (status, body) = when (path) {
                        "/api/activity-config" -> 200 to configJson
                        "/api/activity-state" -> 200 to "-1"
                        "/api/state" -> 200 to """{"changed":false}"""
                        "/export/bluetooth" -> 200 to """{"devices":[]}"""
                        "/api/bt-text" -> {
                            val text = URLDecoder.decode(bodyText.substringAfter("text=", ""), "UTF-8")
                            receivedTexts.add(text)
                            events.add("recv:${label(text)}")
                            if (text == "abc") Thread.sleep(600)
                            events.add("respond:${label(text)}")
                            200 to """{"ok":true,"bytes":${text.length}}"""
                        }
                        else -> 404 to """{"ok":false,"error":"not found"}"""
                    }
                    val bodyBytes = body.toByteArray(Charsets.UTF_8)
                    val reason = if (status == 200) "OK" else "Not Found"
                    val header = (
                        "HTTP/1.1 $status $reason\r\n" +
                            "Content-Type: application/json\r\n" +
                            "Content-Length: ${bodyBytes.size}\r\n" +
                            "Connection: close\r\n\r\n"
                        ).toByteArray(Charsets.ISO_8859_1)
                    val out = s.getOutputStream()
                    out.write(header)
                    out.write(bodyBytes)
                    out.flush()
                }
            } catch (_: Throwable) {
            }
        }

        private fun label(text: String) = text.replace("\b", "<BS>")

        override fun close() {
            closed = true
            runCatching { server.close() }
            worker.join(2_000)
        }
    }

    private fun awaitCondition(timeoutMs: Long = 10_000L, predicate: () -> Boolean) {
        val deadline = System.currentTimeMillis() + timeoutMs
        while (System.currentTimeMillis() < deadline) {
            ShadowLooper.idleMainLooper()
            if (predicate()) return
            Thread.sleep(20)
        }
        ShadowLooper.idleMainLooper()
        assertTrue("Timed out waiting for condition", predicate())
    }

    @Test
    fun `a delete sent while a string is typing lands after the string, never inside it`() {
        val app: Application = RuntimeEnvironment.getApplication()
        StubBtTextServer().use { server ->
            val prefs = HubPrefs(app)
            prefs.updateChecks = false
            prefs.rememberHub(HubEndpoint(name = "stub", host = "127.0.0.1", webUiPort = server.port, hubId = "stub-hub"))
            val vm = MelodiousViewModel(app)
            try {
                awaitCondition { vm.uiState.value.isConnected }

                vm.sendBluetoothKeyboardText("abc")
                vm.sendBluetoothKeyboardText("\b")
                vm.sendBluetoothKeyboardText("d")

                awaitCondition { server.events.contains("respond:d") }
                assertEquals(listOf("abc", "\b", "d"), server.receivedTexts.toList())
                val respondAbc = server.events.indexOf("respond:abc")
                val recvDelete = server.events.indexOf("recv:<BS>")
                assertTrue(
                    "Delete arrived before the string finished: ${server.events}",
                    respondAbc >= 0 && recvDelete > respondAbc,
                )
            } finally {
                vm.onAppBackground()
            }
        }
    }
}
