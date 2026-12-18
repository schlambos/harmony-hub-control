package app.melodious

import android.app.Application
import android.content.Intent
import app.melodious.protocol.model.HubEndpoint
import app.melodious.system.HubPrefs
import app.melodious.system.RemoteActionReceiver
import java.io.BufferedReader
import java.io.InputStreamReader
import java.net.ServerSocket
import java.util.concurrent.atomic.AtomicReference
import kotlin.concurrent.thread
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.shadows.ShadowLooper
import org.robolectric.shadows.ShadowToast

@RunWith(RobolectricTestRunner::class)
@org.robolectric.annotation.Config(sdk = [35])
class SendFailureViewModelTest {

    private class StubServer(private val irSendBody: AtomicReference<String>) : AutoCloseable {
        private val server = ServerSocket(0)
        val port: Int get() = server.localPort
        @Volatile private var closed = false

        private val configJson = """
            {
              "revision": "r1",
              "activityList": {"Activities": []},
              "functionList": {"FunctionMaps": []},
              "mapList": {"ButtonMaps": []},
              "deviceList": {
                "DevicesWithFeatures": [
                  {
                    "Device": {"Id-": 201, "Name": "Shield"},
                    "Commands": [{"Name": "Home", "FunctionId-": 2}]
                  }
                ]
              }
            }
        """.trimIndent()

        private val worker = thread(start = true) {
            while (!closed) {
                val socket = runCatching { server.accept() }.getOrNull() ?: break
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
                        if (contentLength > 0) {
                            val buf = CharArray(contentLength)
                            var read = 0
                            while (read < contentLength) {
                                val n = reader.read(buf, read, contentLength - read)
                                if (n < 0) break
                                read += n
                            }
                        }
                        val (status, body) = when (path) {
                            "/api/activity-config" -> 200 to configJson
                            "/api/activity-state" -> 200 to "-1"
                            "/api/state" -> 200 to """{"changed":false}"""
                            "/export/bluetooth" -> 200 to """{"devices":[]}"""
                            "/api/ir-send" -> 200 to irSendBody.get()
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
        }

        override fun close() {
            closed = true
            runCatching { server.close() }
            worker.join(2_000)
        }
    }

    private fun awaitCondition(timeoutMs: Long = 5_000L, predicate: () -> Boolean) {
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
    fun `failed irSend marks send log entry failed and surfaces error message`() {
        val app: Application = RuntimeEnvironment.getApplication()
        val irResponse = AtomicReference(
            """
            {
              "ok": true,
              "deviceId": "201",
              "command": "Home",
              "sent": false,
              "engineCode": 506,
              "needsPairing": {"deviceId": "201", "kind": "bluetooth", "reason": "bt-not-connected"},
              "reply": "{\"code\":506,\"msg\":\"Bluetooth connection timeout\"}"
            }
            """.trimIndent()
        )
        StubServer(irResponse).use { server ->
            val prefs = HubPrefs(app)
            prefs.updateChecks = false
            prefs.rememberHub(HubEndpoint(name = "stub", host = "127.0.0.1", webUiPort = server.port, hubId = "stub-hub"))
            val vm = MelodiousViewModel(app)
            try {
                awaitCondition { vm.uiState.value.isConnected }

                vm.sendDeviceCommand("201", "Home")
                awaitCondition { vm.uiState.value.sendLog.firstOrNull()?.status != SendStatus.PENDING }

                val entry = vm.uiState.value.sendLog.first()
                assertEquals(SendStatus.FAILED, entry.status)
                assertTrue(
                    "Expected Bluetooth reason in send log error, got: ${entry.error}",
                    entry.error?.contains("Bluetooth", ignoreCase = true) == true,
                )

                val message = vm.uiState.value.message
                assertNotNull("Expected snackbar error message", message)
                assertTrue(message!!.isError)
                assertTrue(
                    "Expected command and device prefix, got: ${message.text}",
                    message.text.startsWith("Couldn't send Home to Shield — "),
                )
                assertTrue(
                    "Expected Bluetooth guidance in snackbar, got: ${message.text}",
                    message.text.contains("Bluetooth", ignoreCase = true),
                )
            } finally {
                vm.onAppBackground()
            }
        }
    }

    @Test
    fun `successful irSend marks send log entry ok without error`() {
        val app: Application = RuntimeEnvironment.getApplication()
        val irResponse = AtomicReference("""{"ok":true,"deviceId":"201","command":"Home","sent":true,"reply":"{\"code\":200}"}""")
        StubServer(irResponse).use { server ->
            val prefs = HubPrefs(app)
            prefs.updateChecks = false
            prefs.rememberHub(HubEndpoint(name = "stub", host = "127.0.0.1", webUiPort = server.port, hubId = "stub-hub"))
            val vm = MelodiousViewModel(app)
            try {
                awaitCondition { vm.uiState.value.isConnected }

                vm.sendDeviceCommand("201", "Home")
                awaitCondition { vm.uiState.value.sendLog.firstOrNull()?.status != SendStatus.PENDING }

                val entry = vm.uiState.value.sendLog.first()
                assertEquals(SendStatus.OK, entry.status)
                assertNull(entry.error)
                assertNull(vm.uiState.value.message)
            } finally {
                vm.onAppBackground()
            }
        }
    }

    @Test
    fun `notification receiver surfaces sent false error instead of claiming hub unreachable`() {
        val app: Application = RuntimeEnvironment.getApplication()
        ShadowToast.reset()
        val irResponse = AtomicReference(
            """
            {
              "ok": true,
              "deviceId": "201",
              "command": "Home",
              "sent": false,
              "engineCode": 403,
              "needsPairing": {"deviceId": "201", "kind": "ip-register", "reason": "ip-reauth"},
              "reply": "{\"code\":403,\"msg\":\"Request Forbidden Reauthentication Required\"}"
            }
            """.trimIndent()
        )
        StubServer(irResponse).use { server ->
            HubPrefs(app).rememberHub(HubEndpoint(name = "stub", host = "127.0.0.1", webUiPort = server.port, hubId = "stub-hub"))
            val intent = Intent(app, RemoteActionReceiver::class.java).apply {
                action = RemoteActionReceiver.ACTION_SEND_KEY
                putExtra(RemoteActionReceiver.EXTRA_DEVICE_ID, "201")
                putExtra(RemoteActionReceiver.EXTRA_COMMAND, "Home")
            }
            RemoteActionReceiver().onReceive(app, intent)
            awaitCondition { ShadowToast.getTextOfLatestToast() != null }
            val toast = ShadowToast.getTextOfLatestToast()
            assertTrue("Expected command failure toast, got: $toast", toast.startsWith("Couldn't send Home — "))
            assertTrue("Expected pairing guidance in toast, got: $toast", toast.contains("pair", ignoreCase = true))
        }
    }

    @Test
    fun `notification receiver still says hub unreachable on network error`() {
        val app: Application = RuntimeEnvironment.getApplication()
        ShadowToast.reset()
        val closedPort = ServerSocket(0).use { it.localPort }
        HubPrefs(app).rememberHub(HubEndpoint(name = "stub", host = "127.0.0.1", webUiPort = closedPort, hubId = "stub-hub"))
        val intent = Intent(app, RemoteActionReceiver::class.java).apply {
            action = RemoteActionReceiver.ACTION_SEND_KEY
            putExtra(RemoteActionReceiver.EXTRA_DEVICE_ID, "201")
            putExtra(RemoteActionReceiver.EXTRA_COMMAND, "Home")
        }
        RemoteActionReceiver().onReceive(app, intent)
        awaitCondition { ShadowToast.getTextOfLatestToast() != null }
        assertEquals("Couldn't reach your hub", ShadowToast.getTextOfLatestToast())
    }

    @Test
    fun `friendlyError preserves status 200 send failure containing 401`() {
        val err = app.melodious.protocol.rest.HubApiException("device 401 refused", 200)
        assertEquals("device 401 refused", MelodiousViewModel.friendlyError(err))
    }
}
