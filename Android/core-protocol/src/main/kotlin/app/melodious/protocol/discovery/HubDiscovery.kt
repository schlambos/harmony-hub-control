package app.melodious.protocol.discovery

import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.model.withSavedHubSettings
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import okhttp3.OkHttpClient
import okhttp3.Request
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.Socket
import java.net.SocketTimeoutException
import java.util.concurrent.TimeUnit
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withPermit

/**
 * Discovers compatible hubs on the local network using:
 * 1. SSDP Multicast (`239.255.255.250:1900`) — stock UPnP discovery responder on `:8088`.
 * 2. Simulator / Emulator & Local HTTP probes (`10.0.2.2:8787`, `10.0.2.2:8080`, `127.0.0.1:8787`)
 *    so the Android Emulator connects to `tools/webui-sim` and `tools/hub-emu` out-of-the-box.
 */
class HubDiscovery(
    private val httpClient: OkHttpClient = OkHttpClient.Builder()
        .connectTimeout(1500, TimeUnit.MILLISECONDS)
        .readTimeout(1500, TimeUnit.MILLISECONDS)
        .build()
) {
    companion object {
        private const val SSDP_ADDRESS = "239.255.255.250"
        private const val SSDP_PORT = 1900

        private val SSDP_MSEARCH_PAYLOAD = buildString {
            append("M-SEARCH * HTTP/1.1\r\n")
            append("HOST: $SSDP_ADDRESS:$SSDP_PORT\r\n")
            append("MAN: \"ssdp:discover\"\r\n")
            append("MX: 2\r\n")
            append("ST: urn:myharmony-com:device:harmony:1\r\n\r\n")
        }

        val DEFAULT_DEV_CANDIDATES = listOf(
            HubEndpoint(
                name = "Hub simulator (Android emulator)",
                host = "10.0.2.2",
                webUiPort = 8787,
                hbusPort = 8088,
                isSimulated = true,
            ),
            HubEndpoint(
                name = "QEMU Hub Emulator (Android Emulator)",
                host = "10.0.2.2",
                webUiPort = 8080,
                hbusPort = 8088,
                isSimulated = false,
            ),
            HubEndpoint(
                name = "Local Loopback Simulator",
                host = "127.0.0.1",
                webUiPort = 8787,
                hbusPort = 8088,
                isSimulated = true,
            ),
        )
    }

    /**
     * Scans the LAN via SSDP multicast + probes known dev/custom endpoints concurrently.
     * Remembered hubs are also probed at their own addresses (with only their own
     * credential), so hubs on other subnets or custom ports still report online.
     */
    suspend fun discoverHubs(
        extraHosts: List<String> = emptyList(),
        ssdpTimeoutMs: Int = 1800,
        savedHubs: List<HubEndpoint> = emptyList(),
    ): List<HubEndpoint> = withContext(Dispatchers.IO) {
        coroutineScope {
            val ssdpDeferred = async { scanSsdp(ssdpTimeoutMs) }
            val devProbes = DEFAULT_DEV_CANDIDATES.map { candidate ->
                async { probeForDiscovery(candidate, savedHubs) }
            }
            val customProbes = extraHosts.map { host ->
                async {
                    probeForDiscovery(HubEndpoint(name = "Hub ($host)", host = host), savedHubs)
                }
            }
            val savedProbes = savedHubs.map { saved ->
                async { probeForDiscovery(saved, savedHubs) }
            }

            val ssdpHosts = ssdpDeferred.await()
            val ssdpVerified = ssdpHosts.map { endpoint ->
                async { probeForDiscovery(endpoint, savedHubs) ?: endpoint }
            }.awaitAll()

            val results = LinkedHashMap<String, HubEndpoint>()
            for (ep in devProbes.awaitAll().filterNotNull() + customProbes.awaitAll().filterNotNull() + ssdpVerified + savedProbes.awaitAll().filterNotNull()) {
                results["${ep.host}:${ep.webUiPort}"] = ep
            }

            // If SSDP multicast is blocked by the router or AP isolation, perform a fast /24 TCP sweep on :8080
            if (results.values.none { !it.isSimulated }) {
                for (ep in sweepLocalSubnetForCodexWebUi(savedHubs)) {
                    results["${ep.host}:${ep.webUiPort}"] = ep
                }
            }
            results.values.toList()
        }
    }

    /**
     * Detects the phone's active IPv4 LAN prefix (e.g., `192.168.0`) and sweeps `.1`..`.254` on port 8080
     * with a 180ms TCP connect timeout and 32-way concurrency (~1.2s total) to locate `codex_webui`.
     */
    private suspend fun sweepLocalSubnetForCodexWebUi(savedHubs: List<HubEndpoint> = emptyList()): List<HubEndpoint> = coroutineScope {
        val prefix = detectLocalIpv4Prefix() ?: return@coroutineScope emptyList()
        val semaphore = Semaphore(32)
        (1..254).map { hostOctet ->
            val ip = "$prefix.$hostOctet"
            async {
                semaphore.withPermit {
                    if (isTcpPortOpen(ip, 8080, timeoutMs = 180)) {
                        val candidate = HubEndpoint(name = "Hub ($ip)", host = ip, webUiPort = 8080)
                        probeForDiscovery(candidate, savedHubs)
                    } else {
                        null
                    }
                }
            }
        }.awaitAll().filterNotNull()
    }

    private fun isTcpPortOpen(host: String, port: Int, timeoutMs: Int): Boolean = try {
        Socket().use { socket ->
            socket.connect(InetSocketAddress(host, port), timeoutMs)
            true
        }
    } catch (_: Exception) {
        false
    }

    private fun detectLocalIpv4Prefix(): String? = try {
        NetworkInterface.getNetworkInterfaces()?.toList().orEmpty()
            .filter { it.isUp && !it.isLoopback }
            .flatMap { it.inetAddresses.toList() }
            .filterIsInstance<Inet4Address>()
            .map { it.hostAddress.orEmpty() }
            .firstOrNull { ip ->
                ip.startsWith("192.168.") || ip.startsWith("10.") || ip.matches(Regex("^172\\.(1[6-9]|2[0-9]|3[0-1])\\..*"))
            }
            ?.substringBeforeLast('.')
    } catch (_: Exception) {
        null
    }

    /**
     * The candidate that is [saved] at a new address, matched by Hub ID
     * only (#563: Wi-Fi off once Ethernet works, a new DHCP lease). A
     * saved hub with no Hub ID yet never matches — guessing would risk
     * substituting a different hub for one that is simply offline — and
     * the candidate at the saved address itself is not a move.
     */
    fun findMovedHub(saved: HubEndpoint, candidates: List<HubEndpoint>): HubEndpoint? {
        if (saved.hubId.isBlank()) return null
        return candidates.firstOrNull { candidate ->
            candidate.hubId.isNotBlank() && candidate.hubId == saved.hubId &&
                (candidate.host != saved.host || candidate.webUiPort != saved.webUiPort)
        }
    }

    /**
     * Rediscover [saved] after its address stopped answering: scan the
     * LAN, read each new-address candidate's Hub ID over :8088, and
     * return [saved] at its new address (with its own saved credential)
     * when the Hub ID matches. Null when nothing matches — the saved hub
     * is simply offline and must not be replaced by another hub.
     */
    suspend fun rediscoverMovedHub(
        saved: HubEndpoint,
        savedHubs: List<HubEndpoint> = listOf(saved),
        fetchHubId: suspend (HubEndpoint) -> String?,
    ): HubEndpoint? {
        if (saved.hubId.isBlank()) return null
        val candidates = discoverHubs(savedHubs = savedHubs)
        val identified = candidates.map { candidate ->
            if (candidate.hubId.isNotBlank() ||
                (candidate.host == saved.host && candidate.webUiPort == saved.webUiPort)
            ) {
                candidate
            } else {
                candidate.copy(hubId = fetchHubId(candidate).orEmpty())
            }
        }
        val moved = findMovedHub(saved, identified) ?: return null
        return moved.copy(
            hubId = saved.hubId,
            basicAuthHeader = saved.basicAuthHeader,
        )
    }

    /**
     * Verify whether `codex_webui` (or `webui-sim`) is answering at `http://<host>:<port>/api/system-status`.
     * The candidate carries only the credential saved for that exact hub, if any.
     */
    fun probeCodexWebUi(candidate: HubEndpoint): HubEndpoint? {
        return probeWithScopedAuth(candidate)
    }

    /**
     * Probe [candidate], attaching only the credential [savedHubs] holds for that exact hub.
     * This is the single path every discovery probe goes through, so an SSDP answer, a dev
     * candidate, or a subnet-sweep hit can never receive another hub's sign-in.
     */
    internal fun probeForDiscovery(
        candidate: HubEndpoint,
        savedHubs: List<HubEndpoint>,
    ): HubEndpoint? {
        val scoped = candidate.copy(basicAuthHeader = null).withSavedHubSettings(savedHubs)
        return probeWithScopedAuth(scoped)
    }

    private fun probeWithScopedAuth(candidate: HubEndpoint): HubEndpoint? {
        val req = Request.Builder()
            .url("${candidate.baseUrl}/api/system-status")
            .apply {
                candidate.basicAuthHeader?.let { header("Authorization", it) }
            }
            .get()
            .build()

        return try {
            httpClient.newCall(req).execute().use { response ->
                if (!response.isSuccessful && response.code != 401) return null
                val body = response.body?.string().orEmpty()
                val json = runCatching { Json.parseToJsonElement(body).jsonObject }.getOrNull()
                val fw = json?.get("firmware")?.jsonPrimitive?.content.orEmpty()
                val uname = json?.get("uname")?.jsonPrimitive?.content.orEmpty()
                val isSim = candidate.isSimulated || uname.contains("sim", ignoreCase = true) || candidate.webUiPort == 8787
                candidate.copy(
                    firmware = fw.ifBlank { candidate.firmware },
                    isSimulated = isSim,
                )
            }
        } catch (_: Exception) {
            null
        }
    }

    private fun scanSsdp(timeoutMs: Int): List<HubEndpoint> {
        val discovered = LinkedHashMap<String, HubEndpoint>()
        try {
            DatagramSocket().use { socket ->
                socket.broadcast = true
                socket.soTimeout = 450
                val payloadBytes = SSDP_MSEARCH_PAYLOAD.toByteArray(Charsets.UTF_8)
                val group = InetAddress.getByName(SSDP_ADDRESS)
                val packet = DatagramPacket(payloadBytes, payloadBytes.size, group, SSDP_PORT)
                socket.send(packet)

                val deadline = System.currentTimeMillis() + timeoutMs
                val buf = ByteArray(2048)
                while (System.currentTimeMillis() < deadline) {
                    try {
                        val recv = DatagramPacket(buf, buf.size)
                        socket.receive(recv)
                        val text = String(recv.data, 0, recv.length, Charsets.UTF_8)
                        val host = recv.address.hostAddress ?: continue
                        if (text.contains("myharmony", ignoreCase = true) ||
                            text.contains("harmony", ignoreCase = true) ||
                            text.contains(":8088")
                        ) {
                            discovered[host] = HubEndpoint(
                                name = "Hub ($host)",
                                host = host,
                                webUiPort = 8080,
                                hbusPort = 8088,
                            )
                        }
                    } catch (_: SocketTimeoutException) {
                        // Continue until deadline
                    }
                }
            }
        } catch (_: Exception) {
            // Multicast unavailable on this interface
        }
        return discovered.values.toList()
    }
}
