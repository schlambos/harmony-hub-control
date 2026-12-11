package app.melodious.system

import android.content.Context
import android.content.SharedPreferences
import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.model.HubNames
import app.melodious.protocol.model.isSameHubAs
import app.melodious.protocol.update.LatestRelease
import kotlinx.serialization.Serializable
import kotlinx.serialization.json.Json

/** One remembered hub. [name] is local to this phone; the hub has no name field. */
@Serializable
data class SavedHub(
    val id: String,
    val host: String,
    val port: Int = 8080,
    val name: String,
    val hubId: String = "",
    val basicAuthHeader: String? = null,
) {
    val endpoint: HubEndpoint
        get() = HubEndpoint(
            name = name,
            host = host,
            webUiPort = port,
            hubId = hubId,
            isSimulated = port == 8787,
            basicAuthHeader = basicAuthHeader,
        )
}

/**
 * Single source of truth for the hubs the user has connected to plus phone-side preferences.
 * Shared by the app UI, the Quick Settings tile, and the widget so they all talk to the active hub.
 *
 * Credentials live in the same SharedPreferences as before (plain, app-private). Moving them to
 * EncryptedSharedPreferences would be a separate change.
 */
class HubPrefs(context: Context) {
    private val prefs: SharedPreferences =
        context.applicationContext.getSharedPreferences("melodious_prefs", Context.MODE_PRIVATE)

    private val json = Json { ignoreUnknownKeys = true }

    /** Remembered hubs, in the order the user added them. */
    fun savedHubs(): List<SavedHub> = readHubs()

    fun activeHub(): SavedHub? {
        val hubs = readHubs()
        val activeId = prefs.getString(KEY_ACTIVE_HUB, null)
        return hubs.firstOrNull { it.id == activeId } ?: hubs.firstOrNull()
    }

    fun savedEndpoint(): HubEndpoint? = activeHub()?.endpoint

    /** Keep the old single-endpoint API working: reads/writes the active remembered hub. */
    fun saveEndpoint(endpoint: HubEndpoint) {
        val state = readHubs().toMutableList()
        val index = findHubIndex(state, endpoint)
        val existing = index >= 0
        val id = if (existing) state[index].id else newHubId(endpoint)
        val saved = SavedHub(
            id = id,
            host = endpoint.host,
            port = endpoint.webUiPort,
            name = if (existing) state[index].name else "",
            hubId = endpoint.hubId,
            basicAuthHeader = endpoint.basicAuthHeader,
        )
        if (existing) state[index] = saved else state += saved
        prefs.edit().putString(KEY_ACTIVE_HUB, id).apply()
        writeHubs(state)
    }

    /**
     * Add or update a hub. [name] is only used when adding; an existing hub keeps its name unless
     * [rename] is called. Returns the saved entry.
     */
    fun rememberHub(
        endpoint: HubEndpoint,
        name: String = "",
        activate: Boolean = true,
    ): SavedHub {
        val state = readHubs().toMutableList()
        val index = findHubIndex(state, endpoint)
        val cleanName = HubNames.normalize(name)
        val saved = if (index >= 0) {
            val old = state[index]
            val finalName = if (cleanName.isNotEmpty()) {
                require(!HubNames.isNameTaken(cleanName, state.map { it.name }, old.name)) {
                    "That name is already used by another hub"
                }
                cleanName
            } else {
                old.name
            }
            old.copy(
                host = endpoint.host,
                port = endpoint.webUiPort,
                hubId = endpoint.hubId.ifBlank { old.hubId },
                basicAuthHeader = endpoint.basicAuthHeader ?: old.basicAuthHeader,
                name = finalName,
            ).also { state[index] = it }
        } else {
            val finalName = if (cleanName.isNotEmpty()) {
                require(!HubNames.isNameTaken(cleanName, state.map { it.name })) {
                    "That name is already used by another hub"
                }
                cleanName
            } else {
                HubNames.generateUniqueName(state.map { it.name })
            }
            SavedHub(
                id = newHubId(endpoint),
                host = endpoint.host,
                port = endpoint.webUiPort,
                name = finalName,
                hubId = endpoint.hubId,
                basicAuthHeader = endpoint.basicAuthHeader,
            ).also { state += it }
        }
        if (activate) prefs.edit().putString(KEY_ACTIVE_HUB, saved.id).apply()
        writeHubs(state)
        return saved
    }

    fun setActiveHub(id: String): SavedHub? {
        val hub = readHubs().firstOrNull { it.id == id } ?: return null
        prefs.edit().putString(KEY_ACTIVE_HUB, id).apply()
        mirrorActiveToLegacyKeys(readHubs())
        return hub
    }

    fun renameHub(id: String, name: String): SavedHub? {
        val cleanName = HubNames.normalize(name)
        require(cleanName.isNotEmpty()) { "Enter a name for this hub" }
        val state = readHubs().toMutableList()
        val index = state.indexOfFirst { it.id == id }
        if (index < 0) return null
        require(!HubNames.isNameTaken(cleanName, state.map { it.name }, state[index].name)) {
            "That name is already used by another hub"
        }
        val renamed = state[index].copy(name = cleanName)
        state[index] = renamed
        writeHubs(state)
        return renamed
    }

    fun removeHub(id: String): SavedHub? {
        val state = readHubs().toMutableList()
        val index = state.indexOfFirst { it.id == id }
        if (index < 0) return null
        val removed = state.removeAt(index)
        if (prefs.getString(KEY_ACTIVE_HUB, null) == id) {
            prefs.edit().apply {
                if (state.isEmpty()) remove(KEY_ACTIVE_HUB) else putString(KEY_ACTIVE_HUB, state.first().id)
            }.apply()
        }
        writeHubs(state)
        return removed
    }

    /** Suggest an unused friendly name, for the "name this hub" prompt. */
    fun suggestHubName(): String = HubNames.generateUniqueName(readHubs().map { it.name })

    private fun findHubIndex(hubs: List<SavedHub>, endpoint: HubEndpoint): Int {
        if (endpoint.hubId.isNotBlank()) {
            val byId = hubs.indexOfFirst { it.hubId.isNotBlank() && it.hubId == endpoint.hubId }
            if (byId >= 0) return byId
        }
        return hubs.indexOfFirst { it.host == endpoint.host && it.port == endpoint.webUiPort }
    }

    private fun newHubId(endpoint: HubEndpoint): String {
        val identity = if (endpoint.hubId.isNotBlank()) {
            "hub:${endpoint.hubId}"
        } else {
            "addr:${endpoint.host}:${endpoint.webUiPort}"
        }
        val digest = java.security.MessageDigest.getInstance("SHA-256")
            .digest(identity.toByteArray(Charsets.UTF_8))
        return "h_" + digest.joinToString("") { "%02x".format(it) }.take(16)
    }

    private fun readHubs(): List<SavedHub> {
        val stored = prefs.getString(KEY_HUBS, null)
        if (!stored.isNullOrBlank()) {
            val parsed = runCatching {
                json.decodeFromString(HubList.serializer(), stored).hubs
            }.getOrNull()
            if (parsed != null) return migrateNames(parsed)
        }
        // Migrate the old single-endpoint keys in place.
        val legacy = legacyEndpoint()
        if (legacy != null) {
            val hub = SavedHub(
                id = newHubId(legacy),
                host = legacy.host,
                port = legacy.webUiPort,
                name = HubNames.generateUniqueName(emptyList()),
                hubId = legacy.hubId,
                basicAuthHeader = legacy.basicAuthHeader,
            )
            writeHubs(listOf(hub))
            prefs.edit().putString(KEY_ACTIVE_HUB, hub.id).apply()
            return listOf(hub)
        }
        return emptyList()
    }

    private fun migrateNames(hubs: List<SavedHub>): List<SavedHub> {
        if (hubs.all { it.name.isNotBlank() }) return hubs
        val used = mutableListOf<String>()
        val out = hubs.map { hub ->
            val named = if (hub.name.isNotBlank()) {
                hub
            } else {
                hub.copy(name = HubNames.generateUniqueName(used))
            }
            used += named.name
            named
        }
        writeHubs(out)
        return out
    }

    private fun legacyEndpoint(): HubEndpoint? {
        val host = prefs.getString(KEY_HOST, null)?.takeIf { it.isNotBlank() } ?: return null
        return HubEndpoint(
            name = "Hub",
            host = host,
            webUiPort = prefs.getInt(KEY_PORT, 8080),
            hubId = prefs.getString(KEY_HUB_ID, "").orEmpty(),
            isSimulated = prefs.getInt(KEY_PORT, 8080) == 8787,
            basicAuthHeader = prefs.getString(KEY_AUTH, null)?.takeIf { it.isNotBlank() },
        )
    }

    private fun writeHubs(hubs: List<SavedHub>) {
        prefs.edit().putString(KEY_HUBS, json.encodeToString(HubList.serializer(), HubList(hubs))).apply()
        mirrorActiveToLegacyKeys(hubs)
    }

    // Keep the old keys in step so a downgrade and any older reader keep
    // pointing at the active hub.
    private fun mirrorActiveToLegacyKeys(hubs: List<SavedHub>) {
        val activeId = prefs.getString(KEY_ACTIVE_HUB, null)
        val active = hubs.firstOrNull { it.id == activeId } ?: hubs.firstOrNull()
        if (active != null) {
            prefs.edit()
                .putString(KEY_HOST, active.host)
                .putInt(KEY_PORT, active.port)
                .putString(KEY_HUB_ID, active.hubId)
                .putString(KEY_AUTH, active.basicAuthHeader)
                .apply()
        } else {
            prefs.edit()
                .remove(KEY_HOST)
                .remove(KEY_PORT)
                .remove(KEY_HUB_ID)
                .remove(KEY_AUTH)
                .apply()
        }
    }

    /** OAuth client_id override for the Logitech catalog; empty means the built-in public one. */
    var logitechClientId: String
        get() = prefs.getString(KEY_CLIENT_ID, "") ?: ""
        set(value) = prefs.edit().putString(KEY_CLIENT_ID, value).apply()

    var volumeKeysEnabled: Boolean
        get() = prefs.getBoolean(KEY_VOLUME_KEYS, true)
        set(value) = prefs.edit().putBoolean(KEY_VOLUME_KEYS, value).apply()

    var hapticsEnabled: Boolean
        get() = prefs.getBoolean(KEY_HAPTICS, true)
        set(value) = prefs.edit().putBoolean(KEY_HAPTICS, value).apply()

    var remoteMode: String
        get() = prefs.getString(KEY_REMOTE_MODE, "BUTTONS") ?: "BUTTONS"
        set(value) = prefs.edit().putString(KEY_REMOTE_MODE, value).apply()

    var notificationRemoteEnabled: Boolean
        get() = prefs.getBoolean(KEY_NOTIF_REMOTE, true)
        set(value) = prefs.edit().putBoolean(KEY_NOTIF_REMOTE, value).apply()

    /** The user answered (or dismissed) the "control from your lock screen" prompt. */
    var notificationPromptHandled: Boolean
        get() = prefs.getBoolean(KEY_NOTIF_PROMPT, false)
        set(value) = prefs.edit().putBoolean(KEY_NOTIF_PROMPT, value).apply()

    /**
     * Activities + running state cached for the home-screen widget, which renders without the app
     * running. Names never contain newlines (hub UI forbids them), so a line-based format is enough.
     */
    var cachedActivities: List<Pair<String, String>>
        get() = prefs.getString(KEY_ACTIVITIES, "").orEmpty().lineSequence()
            .mapNotNull { line -> line.split('\t', limit = 2).takeIf { it.size == 2 }?.let { it[0] to it[1] } }
            .toList()
        set(value) = prefs.edit()
            .putString(KEY_ACTIVITIES, value.joinToString("\n") { (id, name) -> "$id\t${name.replace('\n', ' ')}" })
            .apply()

    var cachedCurrentActivityId: String
        get() = prefs.getString(KEY_CURRENT, "-1") ?: "-1"
        set(value) = prefs.edit().putString(KEY_CURRENT, value).apply()

    /** Activity the widget asked the hub to start and is still waiting on ("-1" = turning off). */
    var widgetPendingActivityId: String?
        get() = prefs.getString(KEY_WIDGET_PENDING, null)
        set(value) = prefs.edit().apply {
            if (value == null) remove(KEY_WIDGET_PENDING) else putString(KEY_WIDGET_PENDING, value)
        }.apply()

    /** Null until the user answers "Check for updates?"; then their choice. */
    var updateChecks: Boolean?
        get() = if (prefs.contains(KEY_UPDATE_CHECKS)) prefs.getBoolean(KEY_UPDATE_CHECKS, false) else null
        set(value) = prefs.edit().apply {
            if (value == null) remove(KEY_UPDATE_CHECKS) else putBoolean(KEY_UPDATE_CHECKS, value)
        }.apply()

    var updateReleaseCandidates: Boolean
        get() = prefs.getBoolean(KEY_UPDATE_RELEASE_CANDIDATES, false)
        set(value) = prefs.edit().putBoolean(KEY_UPDATE_RELEASE_CANDIDATES, value).apply()

    var updateLastChecked: Long
        get() = prefs.getLong(KEY_UPDATE_LAST, 0L)
        set(value) = prefs.edit().putLong(KEY_UPDATE_LAST, value).apply()

    /** A 304 reuses both sets of picks. The old ETag key only had stable picks. */
    val updateEtag: String
        get() = prefs.getString(KEY_UPDATE_PICKS_ETAG, "").orEmpty()

    val updateLatestApp: LatestRelease?
        get() = readUpdatePick(KEY_UPDATE_APP, KEY_UPDATE_CANDIDATE_APP)

    val updateLatestHub: LatestRelease?
        get() = readUpdatePick(KEY_UPDATE_HUB, KEY_UPDATE_CANDIDATE_HUB)

    fun saveUpdatePicks(
        etag: String,
        checkedAt: Long,
        stableApp: LatestRelease?,
        stableHub: LatestRelease?,
        candidateApp: LatestRelease?,
        candidateHub: LatestRelease?,
    ) = prefs.edit().apply {
        writeRelease(KEY_UPDATE_APP, stableApp)
        writeRelease(KEY_UPDATE_HUB, stableHub)
        writeRelease(KEY_UPDATE_CANDIDATE_APP, candidateApp)
        writeRelease(KEY_UPDATE_CANDIDATE_HUB, candidateHub)
        putString(KEY_UPDATE_PICKS_ETAG, etag)
        putLong(KEY_UPDATE_LAST, checkedAt)
    }.apply()

    /** App version the user already said "Later" to; scheduled checks stay quiet about it. */
    var updateDismissed: String
        get() = prefs.getString(KEY_UPDATE_DISMISSED, "").orEmpty()
        set(value) = prefs.edit().putString(KEY_UPDATE_DISMISSED, value).apply()

    var updateDismissedHub: String
        get() = prefs.getString(KEY_UPDATE_DISMISSED_HUB, "").orEmpty()
        set(value) = prefs.edit().putString(KEY_UPDATE_DISMISSED_HUB, value).apply()

    /**
     * Debug builds only: a release-list base URL to use instead of GitHub (set with adb for the
     * emulator self-update test). Release builds never read it.
     */
    val updateTestBase: String
        get() = prefs.getString(KEY_UPDATE_TEST_BASE, "").orEmpty()

    private fun readUpdatePick(stableKey: String, candidateKey: String): LatestRelease? =
        (if (updateReleaseCandidates) readRelease(candidateKey) else null) ?: readRelease(stableKey)

    private fun readRelease(key: String): LatestRelease? =
        prefs.getString(key, null)?.let { runCatching { Json.decodeFromString(LatestRelease.serializer(), it) }.getOrNull() }

    private fun SharedPreferences.Editor.writeRelease(key: String, value: LatestRelease?) {
        if (value == null) remove(key) else putString(key, Json.encodeToString(LatestRelease.serializer(), value))
    }

    @Serializable
    private data class HubList(val hubs: List<SavedHub> = emptyList())

    private companion object {
        const val KEY_HUBS = "saved_hubs"
        const val KEY_ACTIVE_HUB = "active_hub_id"
        const val KEY_HOST = "saved_hub_host"
        const val KEY_PORT = "saved_hub_port"
        const val KEY_HUB_ID = "saved_hub_id"
        const val KEY_AUTH = "saved_hub_auth"
        const val KEY_CLIENT_ID = "logitech_client_id"
        const val KEY_VOLUME_KEYS = "volume_keys_enabled"
        const val KEY_HAPTICS = "haptics_enabled"
        const val KEY_REMOTE_MODE = "remote_mode"
        const val KEY_NOTIF_REMOTE = "notification_remote_enabled"
        const val KEY_NOTIF_PROMPT = "notification_prompt_handled"
        const val KEY_ACTIVITIES = "cached_activities"
        const val KEY_CURRENT = "cached_current_activity"
        const val KEY_WIDGET_PENDING = "widget_pending_activity"
        const val KEY_UPDATE_CHECKS = "update_checks"
        const val KEY_UPDATE_RELEASE_CANDIDATES = "update_release_candidates"
        const val KEY_UPDATE_LAST = "update_last_checked"
        const val KEY_UPDATE_PICKS_ETAG = "update_picks_etag"
        const val KEY_UPDATE_APP = "update_latest_app"
        const val KEY_UPDATE_HUB = "update_latest_hub"
        const val KEY_UPDATE_CANDIDATE_APP = "update_latest_app_with_candidates"
        const val KEY_UPDATE_CANDIDATE_HUB = "update_latest_hub_with_candidates"
        const val KEY_UPDATE_DISMISSED = "update_dismissed"
        const val KEY_UPDATE_DISMISSED_HUB = "update_dismissed_hub"
        const val KEY_UPDATE_TEST_BASE = "update_test_base"
    }
}
