package app.melodious.protocol.model

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.jsonPrimitive

/**
 * What the hub did with a restored backup (`POST /api/import?target=bundle`).
 *
 * [source] is `same-hub`, `other-hub`, or `unknown` (an older backup that doesn't say which
 * hub it came from). [restored] and [skipped] are the hub's own one-line descriptions, ready to
 * show; [skipped] says why, for example Bluetooth pairings from another hub.
 */
data class OwnerBundleRestoreResult(
    val message: String,
    val source: String,
    val restored: List<String>,
    val skipped: List<String>,
    val rebootRecommended: Boolean,
)

/**
 * What this hub offers for a restore (`GET /api/version`): whether it takes a backup as a raw
 * JSON body, and its own id, which says whether a backup is this hub's or another's. A hub
 * that can't say has neither. [signInOn] is null when the hub doesn't report it.
 */
data class HubRestoreSupport(val rawImport: Boolean, val hubId: String, val signInOn: Boolean? = null)

/**
 * What restoring a backup will do on this hub, worked out before anything is sent.
 * [relation] is `same-hub`, `other-hub` or `unknown`. The hub's answer after the restore is
 * the record of what it really did.
 */
data class OwnerBundlePlan(
    val relation: String,
    val version: Int,
    val sourceId: String,
    val hasAccountFiles: Boolean,
    val accountFilesOmitted: Boolean,
    val restore: List<String>,
    val skip: List<String>,
) {
    /** The "also bring the Logitech account files" choice only means something for another hub's backup. */
    fun offersAccounts(devicesOnly: Boolean): Boolean =
        !devicesOnly && hasAccountFiles && relation != OwnerBundleRestore.SAME_HUB

    /** One paragraph saying which case applies. */
    val headline: String
        get() = when (relation) {
            OwnerBundleRestore.SAME_HUB ->
                "This backup was taken on this hub, so everything in it is restored, including Bluetooth devices " +
                    "and the Logitech account files."
            OwnerBundleRestore.OTHER_HUB ->
                "This backup was taken on a different hub ($sourceId). This hub keeps its own identity, Wi-Fi and " +
                    "remote pairings, and the other hub's Bluetooth pairings are skipped."
            else ->
                "This backup doesn't say which hub it came from (it is an older backup). It restores as older " +
                    "versions did, Wi-Fi and Bluetooth devices included. If it came from a different hub, restore " +
                    "devices only, or remove the Bluetooth devices afterwards."
        }
}

/**
 * The checks and the plan for restoring a backup bundle, the same as the web app's Backup page
 * (`backup-model.js`: `validateImportPayload` and `describeRestore`). The hub stays the authority:
 * it validates again and its answer is what the app shows afterwards.
 */
object OwnerBundleRestore {
    const val SAME_HUB = "same-hub"
    const val OTHER_HUB = "other-hub"
    const val UNKNOWN = "unknown"

    /** The hub's limit for a raw restore body (`MAX_IMPORT_BODY`). */
    const val MAX_IMPORT_BYTES = 2 * 1024 * 1024

    private val FORMATS = listOf("harmony-owner-bundle-v1", "harmony-owner-bundle-v2", "harmony-owner-bundle-v3")
    private val ACCOUNT_FILES =
        listOf("account/Context.json", "account/preferences", "account/statedigest", "account/policymgr.json")
    private val CLOUD_ENABLE = setOf("1", "on", "true", "enabled")
    private val CLOUD_DISABLE = setOf("0", "off", "false", "disabled", "allow", "allowed")
    private val json = Json { ignoreUnknownKeys = true; isLenient = true }

    fun support(versionJson: JsonObject?): HubRestoreSupport {
        if (versionJson == null) return HubRestoreSupport(rawImport = false, hubId = "")
        val features = (versionJson["features"] as? JsonArray).orEmpty()
            .mapNotNull { (it as? JsonPrimitive)?.contentOrNull }
        return HubRestoreSupport(
            rawImport = "import-raw" in features,
            hubId = (versionJson["hubId"] as? JsonPrimitive)?.contentOrNull.orEmpty(),
            signInOn = (versionJson["webuiAuthEnabled"] as? JsonPrimitive)?.booleanOrNull,
        )
    }

    /** Why this text can't be restored as a backup, or null when its shape and size are right. */
    fun problem(bundleText: String): String? {
        val text = bundleText.trim()
        if (text.isEmpty()) return "The file is empty."
        val looksRight = text.startsWith("{") && text.endsWith("}") &&
            FORMATS.any { text.contains(it) } && text.contains("\"DeviceList.json\"")
        if (!looksRight) return "This isn't a Melodious backup. Pick the harmony-owner-bundle.json file a backup saved."
        val bytes = text.toByteArray(Charsets.UTF_8).size
        if (bytes > MAX_IMPORT_BYTES) {
            return "The backup is ${formatBytes(bytes.toLong())}, over the hub's 2 MiB limit for a restore."
        }
        // The hub would turn its cloud blocker off for a disable value; a restore never does that.
        val token = extractString(text, "cloud-blocker.conf").trim().split(Regex("\\s+")).first().lowercase()
        if (token.isEmpty() || token in CLOUD_ENABLE) return null
        if (token in CLOUD_DISABLE) {
            return "This backup would turn the cloud blocker off (\"$token\"). A restore can't do that: " +
                "remove cloud-blocker.conf from the backup, or set it to 1."
        }
        return "This backup has an unknown cloud-blocker.conf value (\"$token\")."
    }

    /**
     * What a restore of [bundleText] will do on the hub whose id is [hubId] ("" when it can't be
     * read). Null when the text isn't a JSON object.
     */
    fun describe(
        bundleText: String,
        hubId: String,
        accounts: Boolean = false,
        devicesOnly: Boolean = false,
    ): OwnerBundlePlan? {
        val parsed = runCatching { json.parseToJsonElement(bundleText) }.getOrNull() as? JsonObject ?: return null
        val files = parsed["files"] as? JsonObject ?: parsed
        fun has(key: String): Boolean =
            (files[key] as? JsonPrimitive)?.takeIf { it.isString }?.content?.isNotEmpty() == true

        val sourceId = ((parsed["source"] as? JsonObject)?.get("hubId") as? JsonPrimitive)?.contentOrNull.orEmpty()
        val relation = when {
            sourceId.isEmpty() || hubId.isEmpty() -> UNKNOWN
            sourceId == hubId -> SAME_HUB
            else -> OTHER_HUB
        }
        val hasAccountFiles = ACCOUNT_FILES.any(::has)
        // Exported with web sign-in off: the hub leaves the account files out and says so.
        val accountFilesOmitted = !hasAccountFiles &&
            (parsed["accountFiles"] as? JsonPrimitive)?.contentOrNull == "omitted-signin-off"
        val format = (parsed["format"] as? JsonPrimitive)?.contentOrNull.orEmpty()
        val version = (parsed["formatVersion"] as? JsonPrimitive)?.contentOrNull?.toDoubleOrNull()?.toInt()
            ?.takeIf { it != 0 }
            ?: when {
                format.endsWith("-v3") -> 3
                format.endsWith("-v2") -> 2
                else -> 1
            }
        val restore = mutableListOf<String>()
        val skip = mutableListOf<String>()
        fun plan() = OwnerBundlePlan(relation, version, sourceId, hasAccountFiles, accountFilesOmitted, restore, skip)

        if (devicesOnly) {
            restore += "Devices, functions and protocols"
            skip += "Everything else: activities, button maps, settings, Wi-Fi, Bluetooth, account files"
            if (accountFilesOmitted) skip += "Logitech account files (not in this backup)"
            return plan()
        }
        restore += "Devices, functions, protocols, activities, button maps, automation, MQTT"
        if (relation == OTHER_HUB) {
            skip += "Wi-Fi: this hub keeps its own network"
            if (has("bt-devices.json")) skip += "Bluetooth devices: pairings do not transfer between hubs"
        } else {
            restore += "Wi-Fi"
            if (has("bt-devices.json")) restore += "Bluetooth devices"
        }
        val extras = mutableListOf<String>()
        if (has("timezone.conf")) extras += "time zone"
        if (has("ntp_servers.conf")) extras += "NTP servers"
        if (has("two_screen.conf") || has("multi_remote.conf")) extras += "two-screen and multi-remote settings"
        if (files.keys.any { it.startsWith("resources/") }) extras += "remote settings, favourites and backgrounds"
        if (extras.isNotEmpty()) restore += extras.joinToString(", ").replaceFirstChar { it.uppercase() }
        if (hasAccountFiles) {
            when {
                relation == SAME_HUB -> restore += "Logitech account files"
                accounts -> restore += "Logitech account files (this hub keeps its own id; policymgr.json comes with them)"
                else -> skip += "Logitech account files (turn on the option below to bring them)"
            }
        } else if (accountFilesOmitted) {
            skip += "Logitech account files (not in this backup)"
        }
        return plan()
    }

    fun formatBytes(bytes: Long): String = when {
        bytes < 1024 -> "$bytes B"
        bytes < 1024 * 1024 -> String.format(java.util.Locale.US, "%.1f KB", bytes / 1024.0)
        else -> String.format(java.util.Locale.US, "%.2f MB", bytes / (1024.0 * 1024.0))
    }

    /**
     * The hub's own reading of a string value (`json_string` in the web server): the first
     * `"key"`, the first quote after its colon, up to the closing quote. "" when the key is
     * missing or its value isn't a string, which is exactly what the hub would save.
     */
    private fun extractString(bundle: String, key: String): String {
        val needle = "\"$key\""
        val start = bundle.indexOf(needle)
        if (start < 0) return ""
        var p = bundle.indexOf(':', start + needle.length)
        if (p < 0) return ""
        p += 1
        while (p < bundle.length && bundle[p].isWhitespace()) p++
        if (p >= bundle.length || bundle[p] != '"') return ""
        p += 1
        val out = StringBuilder()
        while (p < bundle.length && bundle[p] != '"') {
            if (bundle[p] == '\\' && p + 1 < bundle.length) {
                p += 1
                out.append(
                    when (bundle[p]) {
                        'n' -> '\n'
                        't' -> '\t'
                        else -> bundle[p]
                    },
                )
            } else {
                out.append(bundle[p])
            }
            p += 1
        }
        return out.toString()
    }
}
