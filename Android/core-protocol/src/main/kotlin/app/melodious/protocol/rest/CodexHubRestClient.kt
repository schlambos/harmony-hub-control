package app.melodious.protocol.rest

import app.melodious.protocol.graph.ActivityGraphBuilder
import app.melodious.protocol.ir.IrProtocolTools
import app.melodious.protocol.model.BluetoothSetup
import app.melodious.protocol.model.BtAdapterStatus
import app.melodious.protocol.model.BtTextHelperStatus
import app.melodious.protocol.model.HaState
import app.melodious.protocol.model.HaStateEnvelope
import app.melodious.protocol.model.HubConfigSnapshot
import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.model.IrCaptureAnalysis
import app.melodious.protocol.model.HubRestoreSupport
import app.melodious.protocol.model.OwnerBundleRestore
import app.melodious.protocol.model.OwnerBundleRestoreResult
import app.melodious.protocol.model.SavedBtDevice
import app.melodious.protocol.model.SavedBtScript
import app.melodious.protocol.catalog.BUILTIN_HUB_PROTOCOLS
import app.melodious.protocol.catalog.CatalogCommandRow
import app.melodious.protocol.catalog.HubCatalogSupport
import app.melodious.protocol.catalog.hubCatalogSupport
import app.melodious.protocol.catalog.hubProtocolNames
import app.melodious.protocol.catalog.supportedHubProtocolNames
import app.melodious.protocol.model.SystemStatusSnapshot
import app.melodious.protocol.update.HubSoftware
import app.melodious.protocol.update.ReleaseVersion
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import okhttp3.FormBody
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody
import okhttp3.RequestBody.Companion.toRequestBody
import java.io.IOException
import java.net.URLEncoder
import java.util.Base64
import java.util.concurrent.TimeUnit

/** `GET /api/ha-state`: [changed] is false when nothing moved since the version asked about. */
data class HaStatePoll(
    val changed: Boolean,
    val envelope: HaStateEnvelope,
)

/** One `/api/state` poll; activity fields are only filled when the digest changed. */
data class HubStatePoll(
    val changed: Boolean,
    val version: String?,
    val activityId: String?,
    val activityStatus: Int?,
    val sleepTimer: app.melodious.protocol.hbus.SleepTimerState? = null,
)

class HubApiException(message: String, val statusCode: Int = 0) : IOException(message)

/**
 * Full Kotlin REST client for `codex_webui` (`http://<hub-ip>:8080`) and `tools/webui-sim` (`:8787`).
 * Mirrors every endpoint in `docs/API.md` and `tools/webui-sim/public/js/api.js`.
 */
class CodexHubRestClient(
    private val httpClient: OkHttpClient = OkHttpClient.Builder()
        .connectTimeout(8, TimeUnit.SECONDS)
        .readTimeout(20, TimeUnit.SECONDS)
        .writeTimeout(15, TimeUnit.SECONDS)
        .build()
) {
    private val jsonParser = Json {
        ignoreUnknownKeys = true
        isLenient = true
    }

    /* Writes go through the hub's offline writer, which says nothing until it
       has saved, reloaded the engine and published. That takes 25-50 s with an
       activity running, and codex_webui waits up to 120 s, so allow longer. */
    private val writerClient: OkHttpClient = httpClient.newBuilder()
        .readTimeout(150, TimeUnit.SECONDS)
        .build()

    // /api/activity-run waits for codex_hbus, whose reply deadline is 95 s.
    // The ordinary 20 s read deadline can expire after the hub has acted.
    private val activityClient: OkHttpClient = httpClient.newBuilder()
        .readTimeout(100, TimeUnit.SECONDS)
        .build()

    companion object {
        private val JSON_MEDIA_TYPE = "application/json; charset=utf-8".toMediaType()
        private val REMOTE_IMAGE_NAME = Regex("[A-Za-z0-9_-]{1,96}")
        private const val REMOTE_IMAGE_MAX_BYTES = 512 * 1024
        private val PNG_SIGNATURE = byteArrayOf(0x89.toByte(), 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a)
        private val ACTIVITY_ID_REGEX = Regex(""""(?:current)?activityId"\s*:\s*"?(-?\d+)"?""", RegexOption.IGNORE_CASE)
        private val RESULT_ID_REGEX = Regex(""""result"\s*:\s*"?(-?\d+)"?""", RegexOption.IGNORE_CASE)
        private val ACTIVITY_STATUS_REGEX = Regex(""""activityStatus"\s*:\s*"?(\d+)""", RegexOption.IGNORE_CASE)
        private val STATE_VERSION_REGEX = Regex(""""stateVersion"\s*:\s*"?(\d+)""", RegexOption.IGNORE_CASE)

        fun buildBasicAuthHeader(username: String, password: String): String {
            val raw = "$username:$password"
            val encoded = Base64.getEncoder().encodeToString(raw.toByteArray(Charsets.ISO_8859_1))
            return "Basic $encoded"
        }

        /**
         * Robust current-activity extractor ported from `tools/webui-sim/public/js/state.js`.
         */
        fun extractCurrentActivityId(payloadText: String): String {
            // codex_webui wraps the HBus reply as an escaped JSON string ("reply":"{\"data\":{\"result\":...}}"),
            // so match against the unescaped text or the quoted keys never line up.
            val text = payloadText.replace("\\", "")
            val match = ACTIVITY_ID_REGEX.find(text) ?: RESULT_ID_REGEX.find(text)
            if (match != null) return match.groupValues[1]
            val trimmed = payloadText.trim().trim('"')
            if (trimmed.matches(Regex("^-?\\d+$"))) return trimmed
            return ""
        }

        fun extractSleepTimer(payloadText: String): app.melodious.protocol.hbus.SleepTimerState? {
            val text = payloadText.replace("\\", "")
            fun num(key: String) = Regex(""""$key"\s*:\s*"?(-?[\d.]+)""").find(text)?.groupValues?.get(1)
            return app.melodious.protocol.hbus.SleepTimerState.fromDigest(
                timerId = num("sleepTimerId")?.toDoubleOrNull()?.toInt(),
                endEpochSeconds = num("sleepTimerValue")?.toDoubleOrNull()?.toLong(),
                hubEpochSeconds = num("time")?.toDoubleOrNull()?.toLong(),
            )
        }

        /** statedigest `activityStatus`: 0 off, 1 starting, 2 running, 3 turning off. */
        fun extractActivityStatus(payloadText: String): Int? =
            ACTIVITY_STATUS_REGEX.find(payloadText.replace("\\", ""))?.groupValues?.get(1)?.toIntOrNull()

        fun extractStateVersion(payloadText: String): String? {
            val unescaped = payloadText.replace("\\", "")
            return STATE_VERSION_REGEX.find(unescaped)?.groupValues?.get(1)
        }

        /**
         * Parse paired RF remote EquadIDs from `GET /api/remotes` (`reply` field from `rf.info`).
         * Mirrors `remotes-model.js` `parseRfInfo` / `wizard.js` `pairedRemotes()`.
         */
        fun extractPairedRemoteEquadIds(reply: JsonElement?): List<String> {
            val obj: JsonObject = when (reply) {
                is JsonObject -> reply
                is JsonPrimitive -> {
                    val text = reply.contentOrNull ?: return emptyList()
                    val start = text.indexOf('{')
                    if (start < 0) return emptyList()
                    runCatching { Json.parseToJsonElement(text.substring(start)).jsonObject }.getOrNull()
                        ?: return emptyList()
                }
                else -> return emptyList()
            }
            val code = (obj["code"] as? JsonPrimitive)?.contentOrNull?.toIntOrNull()
            if (code != 200) return emptyList()
            val data = obj["data"] as? JsonObject ?: return emptyList()
            val devices = data["Devices"] as? JsonArray ?: return emptyList()
            return devices.mapNotNull { el ->
                val dev = el as? JsonObject ?: return@mapNotNull null
                val slot = (dev["DeviceIndex"] as? JsonPrimitive)?.contentOrNull?.toIntOrNull() ?: 0
                val equad = (dev["EquadID"] as? JsonPrimitive)?.contentOrNull?.trim().orEmpty()
                if (slot > 0 && equad.isNotEmpty() && equad != "0") equad else null
            }
        }

        internal fun irSendFailureMessage(result: JsonObject): String {
            val needsPairing = result["needsPairing"] as? JsonObject
            val kind = (needsPairing?.get("kind") as? JsonPrimitive)?.contentOrNull?.trim().orEmpty()
            val reason = (needsPairing?.get("reason") as? JsonPrimitive)?.contentOrNull?.trim().orEmpty()
            when {
                kind == "bt-keyboard" && (reason.isEmpty() || reason == "bt-not-connected") ->
                    return "the device isn't connected over Bluetooth; check that it's on and in range, or reconnect it in Settings › Bluetooth keyboard"
                (kind == "bluetooth" && (reason.isEmpty() || reason == "bt-not-connected")) || reason == "bt-not-connected" ->
                    return "the device isn't connected over Bluetooth; check that it's on and in range, or pair it again from the hub's web page"
                (kind == "ip-register" && (reason.isEmpty() || reason == "ip-reauth")) || reason == "ip-reauth" ->
                    return "the device no longer accepts commands from this hub; pair it again from the hub's web page"
            }
            val reply = (result["reply"] as? JsonPrimitive)
                ?.takeIf { it.isString }
                ?.contentOrNull
                ?.trim()
                .orEmpty()
            return reply.ifEmpty { "the hub did not send it" }
        }
    }

    /**
     * `GET /api/remotes`: EquadIDs of paired RF remotes, or empty when a pairing window is open
     * or the hub's radio didn't answer.
     */
    suspend fun getPairedRemoteEquadIds(endpoint: HubEndpoint): List<String> = withContext(Dispatchers.IO) {
        val root = getJson(endpoint, "/api/remotes")
        extractPairedRemoteEquadIds(root["reply"])
    }

    /**
     * `GET /api/activity-config`: Loads native ActivityList, MapList, FunctionList, DeviceList, and revision.
     */
    suspend fun getActivityConfig(endpoint: HubEndpoint): HubConfigSnapshot = withContext(Dispatchers.IO) {
        val root = getJson(endpoint, "/api/activity-config")
        ActivityGraphBuilder.parseConfigSnapshot(root)
    }

    /**
     * `GET /api/activity-state`: Returns the currently running activity ID (`"-1"` when everything is off).
     */
    suspend fun getActivityState(endpoint: HubEndpoint): String = withContext(Dispatchers.IO) {
        val raw = getRawText(endpoint, "/api/activity-state")
        // An unreadable reply must not be reported as "everything off".
        extractCurrentActivityId(raw).ifEmpty { throw HubApiException("Couldn't read the current activity") }
    }

    /**
     * `GET /api/state?version=<lastVersion>`: Cheap liveness check (`304` with `changed: false` when unchanged).
     */
    suspend fun pollStateDigest(endpoint: HubEndpoint, lastVersion: String?): HubStatePoll =
        withContext(Dispatchers.IO) {
            val query = if (lastVersion.isNullOrBlank()) "" else "?version=$lastVersion"
            val obj = getJson(endpoint, "/api/state$query")
            val changed = obj["changed"]?.jsonPrimitive?.booleanOrNull ?: false
            val reply = obj["reply"]?.toString().orEmpty()
            HubStatePoll(
                changed = changed,
                version = extractStateVersion(reply) ?: lastVersion,
                activityId = if (changed) extractCurrentActivityId(reply).ifEmpty { null } else null,
                activityStatus = if (changed) extractActivityStatus(reply) else null,
                sleepTimer = if (changed) extractSleepTimer(reply) else null,
            )
        }

    /**
     * `GET /api/ha-state?since=<version>`: live Home Assistant device state. The hub always sends the
     * states; `changed` is false when [since] is current and the state isn't stale.
     */
    suspend fun getHaState(endpoint: HubEndpoint, since: Long?): HaStatePoll = withContext(Dispatchers.IO) {
        val query = if (since != null && since > 0) "?since=$since" else ""
        val obj = getJson(endpoint, "/api/ha-state$query")
        HaStatePoll(
            changed = obj["changed"]?.jsonPrimitive?.booleanOrNull ?: true,
            envelope = HaState.parseEnvelope(obj) ?: HaStateEnvelope(0, true, emptyList()),
        )
    }

    /**
     * `POST /api/activity-run`: Starts an activity, or powers off when `activityId == "-1"`.
     */
    suspend fun runActivity(endpoint: HubEndpoint, activityId: String): JsonObject =
        withContext(Dispatchers.IO) {
            postFormJson(
                endpoint = endpoint,
                path = "/api/activity-run",
                fields = mapOf("activityId" to activityId),
                client = activityClient,
            )
        }

    suspend fun powerOff(endpoint: HubEndpoint): JsonObject = runActivity(endpoint, "-1")

    /**
     * `POST /api/activity-save`: Compensated, Hub-local transaction for `ActivityList.json`,
     * `MapList.json`, and `FunctionList.json` with optimistic concurrency (`baseRevision`).
     */
    suspend fun saveActivityGraph(
        endpoint: HubEndpoint,
        baseRevision: String,
        builtGraph: ActivityGraphBuilder.BuiltActivityGraph,
        syncRemote: Boolean = true,
    ): JsonObject = withContext(Dispatchers.IO) {
        val bodyObj = JsonObject(
            mapOf(
                "baseRevision" to JsonPrimitive(baseRevision),
                "syncRemote" to JsonPrimitive(syncRemote),
                "activityList" to builtGraph.activityList,
                "mapList" to builtGraph.mapList,
                "functionList" to builtGraph.functionList,
            )
        )
        postJson(endpoint, "/api/activity-save", bodyObj, writerClient)
    }

    /**
     * `POST /api/device-settings`: power and timing for one device. The hub validates against the
     * device's own commands, saves DeviceList and reloads the engine, restoring the old file on failure.
     */
    suspend fun saveDeviceSettings(endpoint: HubEndpoint, deviceId: String, settings: app.melodious.protocol.model.DeviceSettings): JsonObject =
        withContext(Dispatchers.IO) {
            postJson(endpoint, "/api/device-settings", app.melodious.protocol.model.DeviceSettingsModel.requestBody(deviceId, settings), writerClient)
        }

    /**
     * `POST /api/device-screen`: makes, rebuilds or removes one device's Harmony Touch screen. The
     * hub builds it from the device's commands, saves MapList and publishes, so the Touch pulls it.
     */
    suspend fun saveDeviceScreen(endpoint: HubEndpoint, deviceId: String, remove: Boolean): JsonObject =
        withContext(Dispatchers.IO) {
            postJson(endpoint, "/api/device-screen", app.melodious.protocol.model.DeviceTouchScreens.requestBody(deviceId, remove), writerClient)
        }

    /** Patches the device's hard keys, or resets them to the hub's defaults. */
    suspend fun saveDeviceKeys(
        endpoint: HubEndpoint,
        deviceId: String,
        changes: Map<String, String?>,
        reset: Boolean,
    ): JsonObject = withContext(Dispatchers.IO) {
        val body = app.melodious.protocol.model.DeviceTouchScreens.keyRequestBody(deviceId, changes, reset)
        postJson(endpoint, "/api/device-screen", body, writerClient)
    }

    /**
     * `POST /api/device-screen` with row edits (#310): the name, icon, place and hidden state of the
     * rows the editor shows. The hub rebuilds the screen from the device's commands and applies them,
     * so they survive the next rebuild or Home Assistant push.
     */
    suspend fun saveDeviceScreenRows(
        endpoint: HubEndpoint,
        deviceId: String,
        rows: List<app.melodious.protocol.model.DeviceScreenRow>,
    ): JsonObject = withContext(Dispatchers.IO) {
        val body = app.melodious.protocol.model.DeviceTouchScreens.rowRequestBody(deviceId, rows)
        postJson(endpoint, "/api/device-screen", body, writerClient)
    }

    /**
     * `GET /api/device-state`: what the hub believes each device is on. One entry per device the hub
     * tracks, its input or null when the hub has none yet; devices that report their own state
     * (Home Assistant, network TVs) are not in it. An older hub answers with an empty map.
     */
    suspend fun getDeviceState(endpoint: HubEndpoint): Map<String, String?> = withContext(Dispatchers.IO) {
        val tracked = getJson(endpoint, "/api/device-state")["trackedInputs"] as? JsonObject
            ?: return@withContext emptyMap()
        tracked.mapValues { (_, value) -> (value as? JsonPrimitive)?.contentOrNull }
    }

    /**
     * `POST /api/device-state`: tell the hub what a device is really on. Sends nothing: no infrared,
     * no Bluetooth, no network command; only the hub's own record changes (#307).
     */
    suspend fun setTrackedState(endpoint: HubEndpoint, deviceId: String, value: String): JsonObject =
        withContext(Dispatchers.IO) {
            postJson(
                endpoint,
                "/api/device-state",
                buildJsonObject {
                    put("deviceId", deviceId)
                    put("state", "Input")
                    put("value", value)
                },
                writerClient,
            )
        }

    /**
     * `POST /api/ir-send`: Dispatches a single IR or Bluetooth HID command through the hub.
     *
     * Plain taps always answer HTTP 200 with `ok: true`; `sent: false` means the hub did not send
     * the command (see `docs/API.md` "Send failures"), while older hubs omit `sent`.
     */
    suspend fun irSend(
        endpoint: HubEndpoint,
        deviceId: String,
        command: String,
        functionId: Int? = null,
        activityId: String? = null,
    ): JsonObject = withContext(Dispatchers.IO) {
        val fields = linkedMapOf(
            "deviceId" to deviceId,
            "command" to command,
        )
        if (functionId != null && functionId > 0) fields["functionId"] = functionId.toString()
        if (!activityId.isNullOrBlank()) fields["activityId"] = activityId
        val result = postFormJson(endpoint, "/api/ir-send", fields)
        if ((result["sent"] as? JsonPrimitive)?.booleanOrNull == false) {
            throw HubApiException(irSendFailureMessage(result), 200)
        }
        result
    }

    /**
     * `POST /api/ir-batch-send`: Fires a cancellable batch of commands for hardware discovery.
     */
    suspend fun irBatchSend(
        endpoint: HubEndpoint,
        deviceId: String,
        commands: List<String>,
        delayMs: Int = 120,
        dryRun: Boolean = false,
        runId: String = IrProtocolTools.makeRunId(),
    ): JsonObject = withContext(Dispatchers.IO) {
        postFormJson(
            endpoint = endpoint,
            path = "/api/ir-batch-send",
            fields = mapOf(
                "deviceId" to deviceId,
                "commands" to commands.joinToString("\n"),
                "delayMs" to IrProtocolTools.clampDelay(delayMs).toString(),
                "dryRun" to if (dryRun) "1" else "0",
                "runId" to runId,
            )
        )
    }

    suspend fun irCancelBatch(endpoint: HubEndpoint, runId: String): JsonObject =
        withContext(Dispatchers.IO) {
            postFormJson(endpoint, "/api/ir-cancel", mapOf("runId" to runId))
        }

    /**
     * `POST /api/capture`: Captures a raw/NEC/keycode IR signal from an original physical remote.
     */
    suspend fun captureIrSignal(endpoint: HubEndpoint, timeoutSeconds: Int = 8): IrCaptureAnalysis =
        withContext(Dispatchers.IO) {
            val res = postFormJson(
                endpoint = endpoint,
                path = "/api/capture",
                fields = mapOf("timeout" to timeoutSeconds.coerceIn(3, 15).toString()),
            )
            IrProtocolTools.analyzeCaptureJson(res)
        }

    /**
     * `POST /api/ir-test-learned`: Tests a captured or pasted IR signal before saving.
     */
    suspend fun testLearnedIr(
        endpoint: HubEndpoint,
        deviceId: String,
        name: String,
        mode: String,
        raw: String = "",
        keycode: String = "",
        nec: String = "",
        protocol: String = "2",
    ): JsonObject = withContext(Dispatchers.IO) {
        postFormJson(
            endpoint = endpoint,
            path = "/api/ir-test-learned",
            fields = mapOf(
                "deviceId" to deviceId,
                "name" to name,
                "mode" to mode,
                "raw" to raw,
                "keycode" to keycode,
                "nec" to nec,
                "protocol" to protocol,
            )
        )
    }

    /**
     * `POST /ir/command`: Saves a learned or manual IR command onto a device.
     */
    suspend fun saveIrCommand(
        endpoint: HubEndpoint,
        deviceId: String,
        name: String,
        mode: String,
        raw: String = "",
        keycode: String = "",
        nec: String = "",
        protocol: String = "2",
    ) = withContext(Dispatchers.IO) {
        postFormRaw(
            endpoint = endpoint,
            path = "/ir/command",
            fields = mapOf(
                "deviceId" to deviceId,
                "name" to name,
                "mode" to mode,
                "raw" to raw,
                "keycode" to keycode,
                "nec" to nec,
                "protocol" to protocol,
            )
        )
    }

    /**
     * `POST /api/irdb-import`: Bulk-imports IRDB/Pronto/raw command lines onto a device.
     */
    suspend fun importIrdbCommands(
        endpoint: HubEndpoint,
        deviceId: String,
        payloadLines: String,
    ): JsonObject = withContext(Dispatchers.IO) {
        postFormJson(
            endpoint = endpoint,
            path = "/api/irdb-import",
            fields = mapOf(
                "deviceId" to deviceId,
                "payload" to payloadLines,
            )
        )
    }

    /**
     * `POST /api/bt-call`: Invokes Bluetooth adapter, SSP pairing, connect, or HID report actions.
     * Field sets match the web view: pairing sends action/name/type; scan action/timeout;
     * connect/disconnect action/type/bdaddr (+pin); report action/type/code/gapMs (+bdaddr).
     */
    suspend fun btCall(
        endpoint: HubEndpoint,
        action: String,
        type: String = BluetoothSetup.DEFAULT_PROFILE,
        bdaddr: String = "",
        name: String? = null,
        code: String = "",
        pin: String = "",
        timeoutSeconds: Int? = null,
        gapMs: Int? = null,
    ): BtAdapterStatus = withContext(Dispatchers.IO) {
        val fields = linkedMapOf("action" to action)
        when (action) {
            "pairing_off", "status", "adapter_status", "classic_scan" -> Unit
            "scan" -> {
                if (timeoutSeconds != null) {
                    fields["timeout"] = BluetoothSetup.clampScanTimeout(timeoutSeconds).toString()
                }
            }
            "pairing_on" -> {
                fields["name"] = name?.trim()?.ifEmpty { BluetoothSetup.DEFAULT_PAIRING_NAME }
                    ?: BluetoothSetup.DEFAULT_PAIRING_NAME
                fields["type"] = type
            }
            "connect" -> {
                fields["type"] = type
                fields["bdaddr"] = BluetoothSetup.normalizeAddress(bdaddr)
                if (pin.isNotBlank()) fields["pin"] = pin.trim()
            }
            "disconnect" -> {
                fields["type"] = type
                if (bdaddr.isNotBlank()) fields["bdaddr"] = BluetoothSetup.normalizeAddress(bdaddr)
            }
            "report" -> {
                fields["type"] = type
                if (code.isNotBlank()) fields["code"] = code
                fields["gapMs"] = BluetoothSetup.clampGapMs(gapMs ?: 35).toString()
                if (bdaddr.isNotBlank()) fields["bdaddr"] = BluetoothSetup.normalizeAddress(bdaddr)
            }
            else -> fields["type"] = type
        }

        val json = postFormJson(endpoint, "/api/bt-call", fields)
        BtAdapterStatus(
            action = json["action"]?.jsonPrimitive?.content.orEmpty(),
            connected = json["connected"]?.jsonPrimitive?.booleanOrNull == true,
            detectedAddress = json["detectedAddress"]?.jsonPrimitive?.content.orEmpty(),
            rawOutput = (json["responseRaw"] ?: json["reply"])?.jsonPrimitive?.content.orEmpty(),
            error = json["error"]?.jsonPrimitive?.content.orEmpty(),
        )
    }

    /**
     * `POST /bt/device`: Save a Bluetooth target (same form the web posts).
     * Returns the hub's message from the HTML reply.
     */
    suspend fun saveBtDevice(
        endpoint: HubEndpoint,
        name: String,
        type: String,
        address: String,
        pressMs: Int = 5,
    ): String = withContext(Dispatchers.IO) {
        val raw = postFormRaw(
            endpoint,
            "/bt/device",
            BluetoothSetup.saveDeviceFields(name, type, address, pressMs),
        )
        extractMsgDiv(raw).ifBlank { "Saved Bluetooth device." }
    }

    /** `POST /bt/device` with the device id: update a saved target's press duration. */
    suspend fun updateBtDevicePress(
        endpoint: HubEndpoint,
        device: SavedBtDevice,
        pressMs: Int,
    ): String = withContext(Dispatchers.IO) {
        val raw = postFormRaw(
            endpoint,
            "/bt/device",
            BluetoothSetup.saveDeviceFields(device.name, device.type, device.bdaddr, pressMs, device.id),
        )
        extractMsgDiv(raw).ifBlank { "Saved Bluetooth device." }
    }

    /** `POST /bt/delete-device`. */
    suspend fun deleteBtDevice(endpoint: HubEndpoint, deviceId: String): String =
        withContext(Dispatchers.IO) {
            val raw = postFormRaw(
                endpoint,
                "/bt/delete-device",
                BluetoothSetup.deleteDeviceFields(deviceId),
            )
            extractMsgDiv(raw).ifBlank { "Deleted Bluetooth device." }
        }

    private fun extractMsgDiv(raw: String): String =
        Regex("""<div\s+class=['"]msg['"][^>]*>([\s\S]*?)</div>""", RegexOption.IGNORE_CASE)
            .find(raw)?.groupValues?.get(1)
            ?.replace(Regex("<[^>]+>"), " ")
            ?.replace(Regex("""\s+"""), " ")
            ?.trim()
            .orEmpty()

    /** `POST /bt/command`: save or replace a saved keyboard script. */
    suspend fun saveBtCommand(
        endpoint: HubEndpoint,
        deviceId: String,
        name: String,
        script: String,
        delayMs: Int,
        oldName: String = "",
    ): String = withContext(Dispatchers.IO) {
        val raw = postFormRaw(
            endpoint,
            "/bt/command",
            BluetoothSetup.saveCommandFields(deviceId, name, script, delayMs, oldName),
        )
        extractMsgDiv(raw).ifBlank { "Saved Bluetooth command." }
    }

    /** `POST /bt/delete-command`. */
    suspend fun deleteBtCommand(endpoint: HubEndpoint, deviceId: String, command: String): String =
        withContext(Dispatchers.IO) {
            val raw = postFormRaw(
                endpoint,
                "/bt/delete-command",
                BluetoothSetup.deleteCommandFields(deviceId, command),
            )
            extractMsgDiv(raw).ifBlank { "Deleted Bluetooth command." }
        }

    /** `POST /api/bt-saved-command`: run one saved script. */
    suspend fun sendSavedBtCommand(endpoint: HubEndpoint, deviceId: String, command: String): String =
        withContext(Dispatchers.IO) {
            val json = postFormJson(
                endpoint,
                "/api/bt-saved-command",
                BluetoothSetup.sendSavedCommandFields(deviceId, command),
            )
            json["message"]?.jsonPrimitive?.content.orEmpty().ifBlank { "Sent." }
        }

    /** `POST /api/bt-harmony-device`: publish or remove a Standard-keyboard target. */
    suspend fun setBtHarmonyDevice(endpoint: HubEndpoint, deviceId: String, publish: Boolean): JsonObject =
        withContext(Dispatchers.IO) {
            postFormJson(
                endpoint,
                "/api/bt-harmony-device",
                BluetoothSetup.harmonyDeviceFields(deviceId, publish),
            )
        }

    /**
     * `GET /api/bt-text-status`: Checks the `codex_bthid_keyboard` FIFO daemon status.
     */
    suspend fun getBtTextStatus(endpoint: HubEndpoint): BtTextHelperStatus =
        withContext(Dispatchers.IO) {
            val json = getJson(endpoint, "/api/bt-text-status")
            val runtime = json["runtime"]?.jsonPrimitive?.booleanOrNull == true
            val state = json["state"]?.jsonPrimitive?.content ?: "unknown"
            val live = runtime && state == "listening"
            BtTextHelperStatus(
                runtime = runtime,
                state = state,
                target = json["target"]?.jsonPrimitive?.content.orEmpty(),
                sent = json["sent"]?.jsonPrimitive?.intOrNull ?: 0,
                skipped = json["skipped"]?.jsonPrimitive?.intOrNull ?: 0,
                error = (json["error"] ?: json["detail"])?.jsonPrimitive?.content.orEmpty(),
                live = live,
            )
        }

    /**
     * `POST /api/bt-text`: Streams exact ASCII text from Android's IME / voice dictation to the paired TV/PC.
     */
    suspend fun sendBtText(endpoint: HubEndpoint, text: String): JsonObject =
        withContext(Dispatchers.IO) {
            postFormJson(endpoint, "/api/bt-text", mapOf("text" to text))
        }

    /**
     * `GET /export/bluetooth`: Loads saved Bluetooth inventory & keystroke macro scripts.
     */
    suspend fun getSavedBtDevices(endpoint: HubEndpoint): List<SavedBtDevice> =
        withContext(Dispatchers.IO) {
            val text = runCatching { getRawText(endpoint, "/export/bluetooth") }.getOrDefault("{}")
            val root = runCatching { jsonParser.parseToJsonElement(text).jsonObject }.getOrNull()
                ?: return@withContext emptyList()
            val devices = (root["devices"] as? JsonArray) ?: return@withContext emptyList()
            devices.mapNotNull { el ->
                val d = el as? JsonObject ?: return@mapNotNull null
                val id = d["id"]?.jsonPrimitive?.content.orEmpty()
                val name = d["name"]?.jsonPrimitive?.content.orEmpty()
                if (id.isEmpty() || name.isEmpty()) return@mapNotNull null
                val scripts = ((d["commands"] as? JsonArray) ?: emptyList()).mapNotNull { cEl ->
                    val c = cEl as? JsonObject ?: return@mapNotNull null
                    val cName = c["name"]?.jsonPrimitive?.content.orEmpty()
                    val cScript = c["script"]?.jsonPrimitive?.content.orEmpty()
                    if (cName.isEmpty() || cScript.isEmpty()) return@mapNotNull null
                    SavedBtScript(
                        name = cName,
                        delayMs = (c["delayMs"]?.jsonPrimitive?.intOrNull ?: 35).coerceIn(15, 5000),
                        script = cScript,
                    )
                }
                SavedBtDevice(
                    id = id,
                    name = name,
                    type = d["type"]?.jsonPrimitive?.content ?: "btkeyboard",
                    bdaddr = d["bdaddr"]?.jsonPrimitive?.content.orEmpty(),
                    scripts = scripts,
                    harmony = d["harmony"]?.jsonPrimitive?.booleanOrNull == true,
                    pressMs = BluetoothSetup.clampPressMs(d["pressMs"]?.jsonPrimitive?.intOrNull ?: 5),
                )
            }
        }

    /**
     * `GET /api/system-status` + `/export/cloud` + `/export/timezone`: Loads Hub health & security posture.
     */
    suspend fun getSystemStatus(endpoint: HubEndpoint): SystemStatusSnapshot =
        withContext(Dispatchers.IO) {
            val sys = getJson(endpoint, "/api/system-status")
            val cloudText = runCatching { getRawText(endpoint, "/export/cloud").trim() }.getOrDefault("1")
            val tzText = runCatching { getRawText(endpoint, "/export/timezone").trim() }.getOrDefault("UTC")
            val tzZone = tzText.lineSequence().firstOrNull()?.trim().orEmpty().ifEmpty { "UTC" }
            SystemStatusSnapshot(
                ok = sys["ok"]?.jsonPrimitive?.booleanOrNull ?: true,
                firmware = sys["firmware"]?.jsonPrimitive?.content.orEmpty(),
                uptime = sys["uptime"]?.jsonPrimitive?.content.orEmpty(),
                memTotal = sys["memTotal"]?.jsonPrimitive?.content.orEmpty(),
                memory = sys["memory"]?.jsonPrimitive?.content.orEmpty(),
                uname = sys["uname"]?.jsonPrimitive?.content.orEmpty(),
                mounts = sys["mounts"]?.jsonPrimitive?.content.orEmpty(),
                processes = sys["processes"]?.jsonPrimitive?.content.orEmpty(),
                logs = sys["logs"]?.jsonPrimitive?.content.orEmpty(),
                authMode = sys["authMode"]?.jsonPrimitive?.content ?: "open on local network",
                cloudBlocked = cloudText != "0",
                timezone = tzZone,
            )
        }

    /**
     * `GET /api/version`: the Melodious release the hub runs. Hubs before 1.3.0 have no such
     * route and answer 404, reported as [HubSoftware.Legacy]; null when the hub can't be asked.
     */
    suspend fun getHubSoftware(endpoint: HubEndpoint): HubSoftware? =
        withContext(Dispatchers.IO) {
            try {
                getJson(endpoint, "/api/version")["version"]?.jsonPrimitive?.contentOrNull
                    ?.takeIf { ReleaseVersion.parse(it) != null }
                    ?.let { HubSoftware.Known(it) }
            } catch (e: HubApiException) {
                if (e.statusCode == 404) HubSoftware.Legacy else null
            } catch (e: IOException) {
                null
            }
        }

    /**
     * Night mode for the hub light: `GET /api/version` must list the "night-mode" feature (a hub
     * whose kernel has no light driver, or one older than the feature, doesn't), then
     * `GET /api/night-mode` says whether it is on. [HubNightMode.Unsupported] for a hub without it;
     * null when the hub can't be asked.
     */
    suspend fun getHubNightMode(endpoint: HubEndpoint): HubNightMode? = withContext(Dispatchers.IO) {
        try {
            val version = try {
                getJson(endpoint, "/api/version")
            } catch (e: HubApiException) {
                if (e.statusCode == 404) return@withContext HubNightMode.Unsupported
                return@withContext null
            }
            if (!hubSupportsNightMode(version)) return@withContext HubNightMode.Unsupported
            parseHubNightMode(getJson(endpoint, "/api/night-mode"))
        } catch (e: HubApiException) {
            if (e.statusCode == 404) HubNightMode.Unsupported else null
        } catch (e: IOException) {
            null
        }
    }

    /**
     * USB BLE dongle (W7): `GET /api/version` must list "ble-devices" (only a 6.18 hub with
     * codex_ble bound on hci1 does), then `GET /api/ble/enable` says whether the dongle is
     * switched on. [HubBleEnable.Unsupported] for a hub without it; null when unaskable.
     */
    suspend fun getHubBleEnable(endpoint: HubEndpoint): HubBleEnable? = withContext(Dispatchers.IO) {
        try {
            val version = try {
                getJson(endpoint, "/api/version")
            } catch (e: HubApiException) {
                if (e.statusCode == 404) return@withContext HubBleEnable.Unsupported
                return@withContext null
            }
            if (!hubSupportsBle(version)) return@withContext HubBleEnable.Unsupported
            parseHubBleEnable(getJson(endpoint, "/api/ble/enable"))
        } catch (e: HubApiException) {
            if (e.statusCode == 404) HubBleEnable.Unsupported else null
        } catch (e: IOException) {
            null
        }
    }

    /** `POST /api/ble/enable`: switches the USB BLE dongle on or off (next restart). */
    suspend fun setHubBleEnabled(endpoint: HubEndpoint, enabled: Boolean): HubBleEnable =
        withContext(Dispatchers.IO) {
            parseHubBleEnable(
                postJson(endpoint, "/api/ble/enable", JsonObject(mapOf("enabled" to JsonPrimitive(enabled))))
            )
        }

    /** `GET /api/ble/status`: codex_ble's hci1 bound state via codex_webui. */
    suspend fun getBleStatus(endpoint: HubEndpoint): JsonObject =
        withContext(Dispatchers.IO) { getJson(endpoint, "/api/ble/status") }

    /** `GET /api/ble/scan`: a bounded discovery on the dongle. */
    suspend fun scanBleDevices(endpoint: HubEndpoint, secs: Int = 5): List<BleScanDevice> =
        withContext(Dispatchers.IO) {
            parseBleScanDevices(getJson(endpoint, "/api/ble/scan?secs=$secs&active=1"))
        }

    /** `GET /api/ble/bonds`: bonded BLE peers (identities only). */
    suspend fun getBleBonds(endpoint: HubEndpoint): List<BleBond> =
        withContext(Dispatchers.IO) { parseBleBonds(getJson(endpoint, "/api/ble/bonds")) }

    /** `POST /api/ble/pair`: connect to and bond a BLE device on hci1. */
    suspend fun pairBleDevice(endpoint: HubEndpoint, address: String, addrType: Int): JsonObject =
        withContext(Dispatchers.IO) {
            postJson(
                endpoint, "/api/ble/pair",
                JsonObject(mapOf("address" to JsonPrimitive(address), "addrType" to JsonPrimitive(addrType)))
            )
        }

    /** `POST /api/ble/unpair`: drop a bond on hci1. */
    suspend fun unpairBleDevice(endpoint: HubEndpoint, address: String, addrType: Int): JsonObject =
        withContext(Dispatchers.IO) {
            postJson(
                endpoint, "/api/ble/unpair",
                JsonObject(mapOf("address" to JsonPrimitive(address), "addrType" to JsonPrimitive(addrType)))
            )
        }

    /** `POST /api/ble/hogp/start|stop`: advertise (or stop) as a BLE HID keyboard/remote. */
    suspend fun setBleHogp(endpoint: HubEndpoint, start: Boolean): JsonObject =
        withContext(Dispatchers.IO) {
            postJson(endpoint, if (start) "/api/ble/hogp/start" else "/api/ble/hogp/stop", JsonObject(emptyMap()))
        }

    /** `POST /api/ble/devices`: commit the whole Bluetooth LE device set (CommitBleDevices). */
    suspend fun saveBleDevices(endpoint: HubEndpoint, devices: List<Map<String, String>>): JsonObject =
        withContext(Dispatchers.IO) {
            val list = devices.map { dev ->
                JsonObject(dev.mapValues { JsonPrimitive(it.value) })
            }
            postJson(
                endpoint, "/api/ble/devices",
                JsonObject(mapOf("devices" to kotlinx.serialization.json.JsonArray(list)))
            )
        }

    /** `POST /api/night-mode`: turns night mode on or off and answers the hub's new state. */
    suspend fun setHubNightMode(endpoint: HubEndpoint, enabled: Boolean): HubNightMode =
        withContext(Dispatchers.IO) {
            parseHubNightMode(
                postJson(endpoint, "/api/night-mode", JsonObject(mapOf("enabled" to JsonPrimitive(enabled))))
            )
        }

    /**
     * `POST /api/led`: Flashes or changes the hub's physical front status LED.
     */
    suspend fun setHubLed(endpoint: HubEndpoint, action: String = "fire_command"): JsonObject =
        withContext(Dispatchers.IO) {
            postFormJson(endpoint, "/api/led", mapOf("action" to action))
        }

    /**
     * `GET /export/bundle`: Downloads the complete `harmony-owner-bundle-v3` JSON backup
     * (older hubs send v2; both restore).
     */
    suspend fun downloadOwnerBundle(endpoint: HubEndpoint): String =
        withContext(Dispatchers.IO) {
            getRawText(endpoint, "/export/bundle")
        }

    /**
     * `POST /api/import?target=bundle`: restores a backup, sending the bundle as the raw
     * JSON request body (no URL-encoding, up to the hub's 2 MiB limit). The hub decides
     * what applies: a backup from the same hub restores everything; one from another
     * hub keeps this hub's identity and Wi-Fi and skips Bluetooth pairings, and brings
     * the Logitech account files only when [accounts] is set. [devicesOnly] restores
     * the devices with their functions and protocols and nothing else; [force] restores
     * on a hub that is not ready yet. A hub older than 2.6 has no such route and
     * answers 404: restore through the form route there.
     */
    suspend fun restoreOwnerBundle(
        endpoint: HubEndpoint,
        bundleJson: String,
        accounts: Boolean = false,
        devicesOnly: Boolean = false,
        force: Boolean = false,
    ): OwnerBundleRestoreResult = withContext(Dispatchers.IO) {
        val query = buildString {
            append("target=bundle")
            if (force) append("&force=1")
            if (accounts) append("&accounts=1")
            if (devicesOnly) append("&only=devices")
        }
        val reply = postJsonText(endpoint, "/api/import?$query", bundleJson)
        OwnerBundleRestoreResult(
            message = reply["message"]?.jsonPrimitive?.contentOrNull.orEmpty(),
            source = reply["source"]?.jsonPrimitive?.contentOrNull ?: "unknown",
            restored = (reply["restored"] as? JsonArray)?.mapNotNull { it.jsonPrimitive.contentOrNull }.orEmpty(),
            skipped = (reply["skipped"] as? JsonArray)?.mapNotNull { it.jsonPrimitive.contentOrNull }.orEmpty(),
            rebootRecommended = reply["rebootRecommended"]?.jsonPrimitive?.booleanOrNull ?: false,
        )
    }

    /**
     * `GET /api/version` → whether this hub takes a raw restore, and its own id. A hub that
     * can't say (older, or unreachable here) offers neither.
     */
    suspend fun getHubRestoreSupport(endpoint: HubEndpoint): HubRestoreSupport = withContext(Dispatchers.IO) {
        val version = try {
            getJson(endpoint, "/api/version")
        } catch (e: HubApiException) {
            null
        } catch (e: IOException) {
            null
        }
        OwnerBundleRestore.support(version)
    }

    /** `GET /export/protocols` → protocol names the hub has. Throws on an unreadable reply. */
    suspend fun getHubProtocolNames(endpoint: HubEndpoint): List<String> = withContext(Dispatchers.IO) {
        val raw = getRawText(endpoint, "/export/protocols")
        val parsed = runCatching { jsonParser.parseToJsonElement(raw) }
            .getOrElse { throw HubApiException("couldn't be read") }
        hubProtocolNames(parsed)
    }

    /**
     * `GET /api/version` → what this hub's catalog import adds by itself. A hub that
     * can't say (older than 1.3.0, or unreachable here) is assumed to have only the
     * legacy built-ins, so the preview never promises commands it would refuse (#289).
     */
    suspend fun getHubCatalogSupport(endpoint: HubEndpoint): HubCatalogSupport = withContext(Dispatchers.IO) {
        val version = try {
            getJson(endpoint, "/api/version")
        } catch (e: HubApiException) {
            null
        } catch (e: IOException) {
            null
        }
        hubCatalogSupport(version)
    }

    /** `GET /export/protocols` → protocol names the hub has plus [builtin] (see [getHubCatalogSupport]). */
    suspend fun getSupportedHubProtocolNames(
        endpoint: HubEndpoint,
        builtin: List<String> = BUILTIN_HUB_PROTOCOLS,
    ): List<String> = withContext(Dispatchers.IO) {
        val raw = getRawText(endpoint, "/export/protocols")
        val parsed = runCatching { jsonParser.parseToJsonElement(raw) }
            .getOrElse { throw HubApiException("couldn't be read") }
        supportedHubProtocolNames(parsed, builtin) ?: throw HubApiException("couldn't be read")
    }

    /** `POST /api/catalog-import` with hub rows (and optional bundled protocols) from a catalog package. */
    suspend fun importCatalogCommands(
        endpoint: HubEndpoint,
        deviceId: String,
        rows: List<CatalogCommandRow>,
        protocols: List<JsonObject> = emptyList(),
    ): JsonObject = withContext(Dispatchers.IO) {
        val body = buildJsonObject {
            put("deviceId", deviceId)
            put("commands", buildJsonArray {
                for (row in rows) {
                    add(buildJsonObject {
                        put("name", row.name)
                        put("keycode", row.keycode)
                        put("raw", row.raw)
                        put("protocol", row.protocol)
                    })
                }
            })
            if (protocols.isNotEmpty()) {
                put("protocols", buildJsonArray {
                    for (proto in protocols) add(proto)
                })
            }
        }
        try {
            postJson(endpoint, "/api/catalog-import", body)
        } catch (e: HubApiException) {
            if (e.statusCode == 404) {
                throw HubApiException(
                    "Your hub's Melodious software is older than this app; update the hub",
                    404,
                )
            }
            throw e
        }
    }

    /**
     * `GET /api/favorites?deviceId=<id>`: the favorite channels a screen remote lists for a
     * device, and whether the hub runs action tiles. A hub without the route answers 404.
     */
    suspend fun getFavorites(endpoint: HubEndpoint, deviceId: String): JsonObject = withContext(Dispatchers.IO) {
        getJson(endpoint, "/api/favorites?deviceId=${URLEncoder.encode(deviceId, "UTF-8")}")
    }

    /**
     * `POST /api/favorites`: replaces a device's favorites with [body]
     * (`Favorites.saveBody`). The answer is the new list. The hub refuses a list it can't
     * store with its own message.
     */
    suspend fun saveFavorites(endpoint: HubEndpoint, body: JsonObject): JsonObject = withContext(Dispatchers.IO) {
        postJson(endpoint, "/api/favorites", body)
    }

    /**
     * An image the hub stores for the remote (an activity's own icon), as PNG
     * bytes; null when the hub doesn't hold it (404) or the name isn't one.
     * docs/REMOTE_IMAGES.md
     */
    suspend fun getRemoteImage(endpoint: HubEndpoint, name: String): ByteArray? = withContext(Dispatchers.IO) {
        if (!REMOTE_IMAGE_NAME.matches(name)) return@withContext null
        val request = Request.Builder()
            .url("${endpoint.baseUrl}/api/remote-images/image?name=$name")
            .apply {
                endpoint.basicAuthHeader?.let { header("Authorization", it) }
            }
            .get()
            .build()
        httpClient.newCall(request).execute().use { response ->
            if (response.code == 404) return@withContext null
            if (!response.isSuccessful) {
                throw HubApiException("Image $name: HTTP ${response.code}", response.code)
            }
            val body = response.body ?: return@withContext null
            if (body.contentLength() > REMOTE_IMAGE_MAX_BYTES) return@withContext null
            val bytes = body.bytes()
            if (bytes.size > REMOTE_IMAGE_MAX_BYTES || !isPng(bytes)) null else bytes
        }
    }

    private fun isPng(bytes: ByteArray): Boolean =
        bytes.size >= 8 && PNG_SIGNATURE.indices.all { bytes[it] == PNG_SIGNATURE[it] }

    private fun getRawText(endpoint: HubEndpoint, path: String): String {
        val request = Request.Builder()
            .url("${endpoint.baseUrl}$path")
            .header("Cache-Control", "no-store")
            .apply {
                endpoint.basicAuthHeader?.let { header("Authorization", it) }
            }
            .get()
            .build()

        httpClient.newCall(request).execute().use { response ->
            val raw = response.body?.string().orEmpty()
            if (!response.isSuccessful) {
                throw HubApiException(extractErrorMessage(raw, response.code), response.code)
            }
            return raw
        }
    }

    private fun getJson(endpoint: HubEndpoint, path: String): JsonObject {
        val raw = getRawText(endpoint, path)
        val parsed = runCatching { jsonParser.parseToJsonElement(raw).jsonObject }
            .getOrElse { throw HubApiException("Invalid JSON from $path: ${raw.take(80)}") }
        if (parsed["ok"]?.jsonPrimitive?.booleanOrNull == false) {
            val msg = (parsed["error"] ?: parsed["message"])?.jsonPrimitive?.content ?: "Request failed"
            throw HubApiException(msg, 400)
        }
        return parsed
    }

    private fun postFormRaw(
        endpoint: HubEndpoint,
        path: String,
        fields: Map<String, String>,
        client: OkHttpClient = httpClient,
    ): String {
        val formBody = FormBody.Builder().apply {
            fields.forEach { (k, v) -> add(k, v) }
        }.build()
        val request = Request.Builder()
            .url("${endpoint.baseUrl}$path")
            .header("Cache-Control", "no-store")
            .apply {
                endpoint.basicAuthHeader?.let { header("Authorization", it) }
            }
            .post(formBody)
            .build()

        client.newCall(request).execute().use { response ->
            val raw = response.body?.string().orEmpty()
            if (!response.isSuccessful) {
                throw HubApiException(extractErrorMessage(raw, response.code), response.code)
            }
            return raw
        }
    }

    private fun postFormJson(
        endpoint: HubEndpoint,
        path: String,
        fields: Map<String, String>,
        client: OkHttpClient = httpClient,
    ): JsonObject {
        val raw = postFormRaw(endpoint, path, fields, client)
        if (raw.isBlank()) return JsonObject(mapOf("ok" to JsonPrimitive(true)))
        val parsed = runCatching { jsonParser.parseToJsonElement(raw).jsonObject }
            .getOrElse { return JsonObject(mapOf("ok" to JsonPrimitive(true), "raw" to JsonPrimitive(raw))) }
        if (parsed["ok"]?.jsonPrimitive?.booleanOrNull == false) {
            val msg = (parsed["error"] ?: parsed["message"])?.jsonPrimitive?.content ?: "Operation failed"
            throw HubApiException(msg, 400)
        }
        return parsed
    }

    private fun postJson(
        endpoint: HubEndpoint,
        path: String,
        body: JsonElement,
        client: OkHttpClient = httpClient,
    ): JsonObject = postJsonText(endpoint, path, body.toString(), client)

    /** POSTs `text` as the JSON body exactly as given (a backup is not re-serialized). */
    private fun postJsonText(
        endpoint: HubEndpoint,
        path: String,
        text: String,
        client: OkHttpClient = httpClient,
    ): JsonObject = postRequest(endpoint, path, text.toRequestBody(JSON_MEDIA_TYPE), client)

    private fun postRequest(
        endpoint: HubEndpoint,
        path: String,
        requestBody: RequestBody,
        client: OkHttpClient = httpClient,
    ): JsonObject {
        val request = Request.Builder()
            .url("${endpoint.baseUrl}$path")
            .header("Cache-Control", "no-store")
            .apply {
                endpoint.basicAuthHeader?.let { header("Authorization", it) }
            }
            .post(requestBody)
            .build()

        client.newCall(request).execute().use { response ->
            val raw = response.body?.string().orEmpty()
            val parsed = runCatching { jsonParser.parseToJsonElement(raw).jsonObject }.getOrNull()
            if (!response.isSuccessful || parsed?.get("ok")?.jsonPrimitive?.booleanOrNull == false) {
                val reason = parsed?.get("error")
                val msg = when (reason) {
                    is JsonObject -> (reason["message"] ?: reason["code"])?.jsonPrimitive?.content
                    else -> (reason ?: parsed?.get("message"))?.jsonPrimitive?.content
                } ?: extractErrorMessage(raw, response.code)
                throw HubApiException(msg, response.code)
            }
            return parsed ?: JsonObject(mapOf("ok" to JsonPrimitive(true)))
        }
    }

    suspend fun getPlugins(endpoint: HubEndpoint): JsonObject = withContext(Dispatchers.IO) {
        getJson(endpoint, "/api/plugins/v1")
    }

    suspend fun getPluginHealth(endpoint: HubEndpoint): JsonObject = withContext(Dispatchers.IO) {
        getJson(endpoint, "/api/plugins/v1/health")
    }

    suspend fun getPluginDevices(endpoint: HubEndpoint, pluginId: String): JsonObject =
        withContext(Dispatchers.IO) {
            require(Regex("[a-z0-9][a-z0-9_.-]{1,47}").matches(pluginId))
            getJson(endpoint, "/api/plugins/v1/devices?pluginId=$pluginId")
        }

    suspend fun savePluginDevice(endpoint: HubEndpoint, values: JsonObject): JsonObject =
        withContext(Dispatchers.IO) {
            postJson(endpoint, "/api/plugins/v1/devices", values, writerClient)
        }

    suspend fun pluginPair(endpoint: HubEndpoint, pluginId: String, action: String, params: JsonObject): JsonObject =
        withContext(Dispatchers.IO) {
            require(Regex("[a-z0-9][a-z0-9_.-]{1,47}").matches(pluginId))
            require(action in setOf("start", "status", "submit", "cancel"))
            postJson(endpoint, "/api/plugins/v1/pair", buildJsonObject {
                put("id", pluginId)
                put("action", action)
                put("params", params)
            }, writerClient)
        }

    suspend fun uploadPlugin(endpoint: HubEndpoint, bytes: ByteArray, inspect: Boolean): JsonObject =
        withContext(Dispatchers.IO) {
            require(bytes.size <= 256 * 1024)
            val route = if (inspect) "inspect" else "install"
            postRequest(endpoint, "/api/plugins/v1/$route", bytes.toRequestBody("application/octet-stream".toMediaType()))
        }

    suspend fun changePlugin(endpoint: HubEndpoint, id: String, rollback: Boolean): JsonObject =
        withContext(Dispatchers.IO) {
            val route = if (rollback) "rollback" else "remove"
            postJson(endpoint, "/api/plugins/v1/$route", buildJsonObject { put("id", id) })
        }

    /**
     * `GET /api/home-control/devices`: the smart-home devices the Logitech app added (#352). They
     * live in the hub's `AutomationConfig.json`, not in `DeviceList`; each carries what a removal
     * would clear. A hub without the route answers 404, which the caller may treat as "none".
     */
    suspend fun getHomeControlDevices(endpoint: HubEndpoint): List<app.melodious.protocol.model.HomeControlDevice> =
        withContext(Dispatchers.IO) {
            app.melodious.protocol.model.HomeControlDevice.fromAnswer(getJson(endpoint, "/api/home-control/devices"))
        }

    /**
     * `POST /api/home-control/remove`: removes one of those devices and every reference to it, and
     * its bridge or account entry when nothing is left on it. The hub backs both resources up
     * first and puts them back if a save or the engine reload fails.
     */
    suspend fun removeHomeControlDevice(endpoint: HubEndpoint, deviceId: String, dryRun: Boolean = false): JsonObject =
        withContext(Dispatchers.IO) {
            postJson(
                endpoint,
                "/api/home-control/remove",
                buildJsonObject {
                    put("deviceId", deviceId)
                    put("dryRun", dryRun)
                },
                writerClient,
            )
        }

    /**
     * `POST /api/home-control/restore`: adds a removed home-control device back (#504) by clearing
     * its recorded removal, so a bridge that still reports it keeps it instead of the hub sweeping
     * it out again. References its removal cleared (buttons, activity steps) are not recreated.
     */
    suspend fun restoreHomeControlDevice(endpoint: HubEndpoint, deviceId: String): JsonObject =
        withContext(Dispatchers.IO) {
            postJson(
                endpoint,
                "/api/home-control/restore",
                buildJsonObject {
                    put("deviceId", deviceId)
                },
                writerClient,
            )
        }

    private fun extractErrorMessage(raw: String, code: Int): String {
        val jsonErr = runCatching {
            val obj = jsonParser.parseToJsonElement(raw).jsonObject
            (obj["error"] ?: obj["message"])?.jsonPrimitive?.content
        }.getOrNull()
        if (!jsonErr.isNullOrBlank()) return jsonErr
        val msgDiv = Regex("""<div\s+class=['"]msg['"][^>]*>([\s\S]*?)</div>""", RegexOption.IGNORE_CASE)
            .find(raw)?.groupValues?.get(1)
            ?.replace(Regex("<[^>]+>"), " ")
            ?.trim()
        if (!msgDiv.isNullOrBlank()) return msgDiv
        return raw.take(120).ifBlank { "HTTP $code" }
    }
}
