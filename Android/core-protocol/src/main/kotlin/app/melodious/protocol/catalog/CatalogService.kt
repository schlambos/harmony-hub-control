package app.melodious.protocol.catalog

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.delay
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import kotlinx.serialization.json.jsonPrimitive
import java.time.Instant

data class CatalogSession(val accountId: String, val tokens: CatalogTokens)

data class CatalogStatus(val signedIn: Boolean)

suspend fun harmonySignin(
    http: CatalogHttp,
    tokens: CatalogTokens,
    afterBrowserSignIn: Boolean = false,
): CatalogSession {
    val body = buildJsonObject {
        put("access_token", JsonPrimitive(tokens.accessToken))
        if (tokens.idToken.isNotEmpty()) {
            put("id_token", JsonPrimitive(tokens.idToken))
        }
    }
    val (status, payload) = http.postJson(HARMONY_SIGNIN_URL, body, bearer = tokens.accessToken)
    if (status != 200) {
        throw CatalogError(
            if (afterBrowserSignIn) {
                refusedAfterBrowserMessage(status)
            } else {
                rejectedMessage("Harmony rejected the bootstrap", status, browserHint = true)
            }
        )
    }
    val obj = payload as? JsonObject
        ?: throw CatalogError("Harmony's signin did not return an object")
    val inner = (obj["SigninResult"] as? JsonObject) ?: obj
    val accountId = ((inner["AccountId"] ?: obj["AccountId"]) as? JsonPrimitive)
        ?.takeIf { it.isString }?.content?.takeIf { it.isNotEmpty() }
        ?: throw CatalogError("Harmony's signin did not return an AccountId")
    val locked = (inner["IsLockedOut"] as? JsonPrimitive)?.booleanOrNull == true ||
        (obj["IsLockedOut"] as? JsonPrimitive)?.booleanOrNull == true
    if (locked) throw CatalogError("the Harmony account is locked")
    return CatalogSession(accountId, tokens)
}

/**
 * Mirror Logitech's app after the token exchange (en.desktop-app-main.js:
 * SocialLogin -> lip.userInfo -> license-agreement -> createAccountUsingLIDS):
 * read harmony_tou_accepted from identity/userinfo; if it is not true, ask,
 * post the acceptance to identity/changeclaims, then sign in to Harmony with
 * the access token only (the id_token is dropped, shown as an empty idToken).
 * A failed userinfo call falls back to the tokens as exchanged, as before.
 */
suspend fun ensureTouAccepted(
    http: CatalogHttp,
    tokens: CatalogTokens,
    clientId: String?,
    confirmTou: TouAcceptConsent?,
): CatalogTokens {
    val info = try {
        http.get(
            "$USERINFO_URL?client_id=${effectiveClientId(clientId)}",
            bearer = tokens.accessToken,
            authenticated = true,
        )
    } catch (e: CancellationException) {
        throw e
    } catch (_: Throwable) {
        return tokens
    }
    val payload = info.payload as? JsonObject
    if (info.status != 200 || payload == null || !payload.containsKey("harmony_tou_accepted")) {
        return tokens
    }
    val acceptedClaim = (payload["harmony_tou_accepted"] as? JsonPrimitive)?.booleanOrNull == true
    if (acceptedClaim) return tokens
    if (confirmTou == null || !confirmTou(HARMONY_TOU_URL)) {
        throw CatalogError(TOU_REFUSAL_MESSAGE)
    }
    val claim = buildJsonObject {
        put("harmony_data_consent", JsonPrimitive(false))
        put("harmony_optin_accepted", JsonPrimitive(false))
        put("harmony_tou_accepted", JsonPrimitive(true))
        put("client_id", effectiveClientId(clientId))
    }
    val claimResult = http.postJson(CHANGECLAIMS_URL, claim, bearer = tokens.accessToken)
    if (claimResult.status != 200) {
        throw CatalogError(
            "Logitech did not accept the Harmony terms; try again later (HTTP ${claimResult.status})"
        )
    }
    return tokens.copy(idToken = "")
}

/**
 * The signed-in catalog session, ported from the desktop app's catalog
 * service: saved tokens first, one silent refresh, then one browser
 * sign-in. Every call is serialized; status is local and never networks.
 */
class CatalogService(
    private val http: CatalogHttp,
    private val tokenStore: TokenStore,
    private val signInLauncher: SignInLauncher? = null,
    private val clientIdProvider: () -> String = { DEFAULT_CLIENT_ID },
    private val sleep: suspend (Long) -> Unit = { delay(it) },
    /** Asked before anything is written to the Logitech account; without it, nothing is. */
    private val confirmAccountWrite: AccountWriteConsent? = null,
    /** Asked to accept Logitech's Harmony terms when the account has not; without it, that sign-in stops. */
    private val confirmTouAccept: TouAcceptConsent? = null,
) {
    private val mutex = Mutex()
    private var inMemoryTokens: CatalogTokens? = null
    private var currentSession: CatalogSession? = null
    private var cachedOperations: Map<String, CatalogOperation>? = null

    private data class LastSearch(
        val manufacturer: String,
        val model: String,
        val raw: JsonElement,
        val matches: List<JsonObject>,
    )

    private var lastSearch: LastSearch? = null

    fun status(): CatalogStatus =
        CatalogStatus(currentSession != null || loadStoredTokens() != null)

    suspend fun signIn(): CatalogStatus = mutex.withLock {
        try {
            ensureActiveSessionLocked()
            CatalogStatus(true)
        } catch (e: CatalogError) {
            if (e.message == "Sign in to Logitech first") CatalogStatus(false) else throw e
        }
    }

    suspend fun signOut(): CatalogStatus = mutex.withLock {
        clearStoredLocked()
        CatalogStatus(false)
    }

    internal suspend fun ensureSession(): CatalogSession = mutex.withLock {
        ensureActiveSessionLocked()
    }

    private suspend fun ensureActiveSessionLocked(): CatalogSession {
        currentSession?.let { return it }
        try {
            val session = ensureSessionLocked()
            currentSession = session
            return session
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            clearStoredLocked()
            throw e
        }
    }

    private suspend fun ensureSessionLocked(): CatalogSession {
        var tokens = loadStoredTokens()
        if (tokens != null) {
            try {
                return harmonySignin(http, tokens)
            } catch (e: CancellationException) {
                throw e
            } catch (_: Exception) {
                // Saved access_token rejected; try one silent refresh next.
            }
            try {
                val refreshed = oauthRefresh(http, tokens, clientIdProvider())
                saveStoredTokens(refreshed)
                tokens = refreshed
                return harmonySignin(http, refreshed)
            } catch (e: CancellationException) {
                throw e
            } catch (_: Exception) {
                // Silent refresh failed; fall through to interactive sign-in once.
            }
        }

        val launcher = signInLauncher ?: throw CatalogError("Sign in to Logitech first")
        val pair = pkcePair()
        val clientId = clientIdProvider()
        val url = authorizeUrl(clientId, pair.challenge, pair.state)
        val freshTokens = when (val result = launcher.launch(url)) {
            SignInLaunchResult.Cancelled -> throw CatalogError("Sign in to Logitech first")
            is SignInLaunchResult.Returned -> {
                val code = parseCallback(result.callbackUrl, pair.state)
                oauthExchange(http, clientId, code, pair.verifier)
            }
        }
        saveStoredTokens(freshTokens)
        val signinTokens = ensureTouAccepted(http, freshTokens, clientId, confirmTouAccept)
        return harmonySignin(http, signinTokens, afterBrowserSignIn = true)
    }

    private fun loadStoredTokens(): CatalogTokens? {
        inMemoryTokens?.let { return it }
        val stored = runCatching { tokenStore.load() }.getOrNull()
        if (stored != null) inMemoryTokens = stored
        return stored
    }

    private fun saveStoredTokens(tokens: CatalogTokens) {
        inMemoryTokens = tokens
        runCatching { tokenStore.save(tokens) }
    }

    private fun clearStoredLocked() {
        inMemoryTokens = null
        currentSession = null
        cachedOperations = null
        lastSearch = null
        runCatching { tokenStore.clear() }
        runCatching { http.clearCookies() }
    }

    private fun validateCatalogString(value: String, fieldName: String): String {
        if (value.any { it.code <= 0x1F || it.code == 0x7F }) {
            throw CatalogError("Invalid $fieldName: control characters are not allowed")
        }
        val trimmed = value.trim()
        if (trimmed.length !in 1..64) {
            throw CatalogError("Invalid $fieldName: must be 1 to 64 characters")
        }
        return trimmed
    }

    private fun validateCatalogId(id: Long): Long {
        if (id <= 0) throw CatalogError("Invalid catalog device id: must be a positive integer")
        return id
    }

    suspend fun checkModel(manufacturer: String, model: String): CatalogModelCheck {
        val m = validateCatalogString(manufacturer, "manufacturer")
        val n = validateCatalogString(model, "model")
        return mutex.withLock { checkDeviceModel(http, m, n) }
    }

    suspend fun search(manufacturer: String, model: String): List<CatalogSearchMatch> {
        val m = validateCatalogString(manufacturer, "manufacturer")
        val n = validateCatalogString(model, "model")
        return mutex.withLock {
            lastSearch = null
            val raw = withCatalogRetryLocked { catalog -> catalog.search(m, n) }
            val matches = searchMatches(raw)
            if (matches.isEmpty()) {
                throw CatalogError("No catalog device matches $m $n")
            }
            lastSearch = LastSearch(m, n, raw, matches)
            formatSearchMatches(matches, m, n)
        }
    }

    suspend fun download(id: Long, manufacturer: String, model: String): JsonObject {
        val validId = validateCatalogId(id)
        val m = validateCatalogString(manufacturer, "manufacturer")
        val n = validateCatalogString(model, "model")
        return mutex.withLock {
            withCatalogRetryLocked { catalog ->
                val result = catalog.globalDevices(listOf(validId))
                val arr = result as? JsonArray
                val device = arr?.singleOrNull() as? JsonObject
                    ?: throw CatalogError("GetGlobalDevices did not return the device")
                val returnedId = ((device["Id"] ?: device["Id-"]) as? JsonPrimitive)
                    ?.let { parseIntegerElement(it) }
                if (returnedId != validId) {
                    throw CatalogError("The catalog returned a different device; search again")
                }
                val versionPrim = device["DefaultGlobalLanguageVersionId"] as? JsonPrimitive
                if (versionPrim == null || versionPrim is kotlinx.serialization.json.JsonNull ||
                    versionPrim.booleanOrNull != null
                ) {
                    throw CatalogError("the device carries no language version id")
                }
                val commands = catalog.globalLanguageCommands(versionPrim)
                if (commands !is JsonArray) {
                    throw CatalogError("The catalog returned no command list")
                }
                val matched = lastSearch?.matches?.firstOrNull { candidate ->
                    ((candidate["Id-"] ?: candidate["Id"]) as? JsonPrimitive)
                        ?.let { parseIntegerElement(it) } == validId
                } ?: buildJsonObject {
                    put("Id-", JsonPrimitive(validId))
                    put("Manufacturer", m)
                    put("DeviceModel", n)
                }
                val (bundledProtocols, protocolFetch) =
                    fetchNeededProtocols(
                        catalog, commands, match = matched, globalDevice = device, sleep = sleep,
                        confirm = confirmAccountWrite,
                    )
                val searchResult: JsonElement = lastSearch?.raw ?: buildJsonObject {
                    put("Matches", buildJsonArray { add(matched) })
                    put("Status", JsonPrimitive(0))
                }
                buildPackage(
                    manufacturer = m,
                    model = n,
                    searchResult = searchResult,
                    selectedMatch = matched,
                    globalDevice = device,
                    languageCommands = commands,
                    generatedAt = Instant.now().toString(),
                    protocols = JsonArray(bundledProtocols),
                    protocolFetch = protocolFetch,
                )
            }
        }
    }

    private suspend fun <T> withCatalogRetryLocked(action: suspend (GlobalCatalogClient) -> T): T {
        val session = ensureActiveSessionLocked()
        var catalog = GlobalCatalogClient(http, session, cachedOperations)
        try {
            val result = action(catalog)
            cachedOperations = catalog.operations()
            return result
        } catch (e: CancellationException) {
            throw e
        } catch (e: CatalogError) {
            if (!e.accessDenied) throw e
            val refreshToken = session.tokens.refreshToken
            if (refreshToken.isNullOrEmpty()) {
                clearStoredLocked()
                throw e
            }
            try {
                val refreshed = oauthRefresh(http, session.tokens, clientIdProvider())
                saveStoredTokens(refreshed)
                val newSession = harmonySignin(http, refreshed)
                currentSession = newSession
                catalog = GlobalCatalogClient(http, newSession, cachedOperations)
                val result = action(catalog)
                cachedOperations = catalog.operations()
                return result
            } catch (e2: CancellationException) {
                throw e2
            } catch (_: Exception) {
                clearStoredLocked()
                throw CatalogError("Logitech refused the catalog session; sign in again")
            }
        }
    }
}

/**
 * The protocol records [commands] need, plus a note saying where each came from or that
 * Logitech didn't provide it (`resources.protocol_fetch`, as harmony_catalog.py
 * fetch_needed_protocols writes it). The account's ProtocolList comes first; protocols it
 * lacks come by briefly adding the device to the account when the catalog [match] is known
 * ([fetchProtocolsByAddingDevice]). Only an access-denied session throws.
 */
internal suspend fun fetchNeededProtocols(
    catalog: CatalogAccountApi,
    commands: JsonElement?,
    match: JsonObject? = null,
    globalDevice: JsonObject? = null,
    sleep: suspend (Long) -> Unit = { delay(it) },
    confirm: AccountWriteConsent? = null,
    log: (String) -> Unit = {},
): Pair<List<JsonObject>, JsonObject> {
    val (needIds, needNames) = neededProtocolRefs(commands)
    val needed = needNames.sorted()
    val ids = protocolIdsByName(commands)
    val sources = LinkedHashMap<String, String>()
    var accountAdd: JsonObject? = null
    fun note(status: String, detail: String, found: List<String>, ops: List<String>, stillNeeded: Set<String> = needNames) = buildJsonObject {
        put("status", status)
        put("detail", detail)
        put("needed", buildJsonArray { needed.forEach { add(JsonPrimitive(it)) } })
        put("found", buildJsonArray { found.forEach { add(JsonPrimitive(it)) } })
        put("missing", buildJsonArray { needed.filter { it in stillNeeded && it !in found }.forEach { add(JsonPrimitive(it)) } })
        put("operations", buildJsonArray { ops.forEach { add(JsonPrimitive(it)) } })
        put("ids", buildJsonObject { ids.forEach { (name, id) -> put(name, JsonPrimitive(id)) } })
        put("sources", buildJsonObject { sources.forEach { (name, from) -> put(name, from) } })
        accountAdd?.let { put("account_add", it) }
    }
    if (needIds.isEmpty() && needNames.isEmpty()) return emptyList<JsonObject>() to note("not-needed", "", emptyList(), emptyList())
    var ops = emptyList<String>()
    val accountProtocols = try {
        ops = catalog.operations().keys.filter { it.contains("protocol", ignoreCase = true) }.sorted()
        if (PROTOCOL_LIST_OPERATION !in ops) {
            return emptyList<JsonObject>() to note(
                "not-offered",
                "Logitech's service list has no $PROTOCOL_LIST_OPERATION for this sign-in",
                emptyList(),
                ops,
            )
        }
        catalog.protocolList()
    } catch (e: CancellationException) {
        throw e
    } catch (e: CatalogError) {
        if (e.accessDenied) throw e
        return emptyList<JsonObject>() to note("failed", e.message ?: "unknown error", emptyList(), ops)
    } catch (e: Exception) {
        return emptyList<JsonObject>() to note("failed", e.message ?: e.javaClass.simpleName, emptyList(), ops)
    }
    val protocols = selectNeededProtocols(accountProtocols, commands).toMutableList()
    protocols.forEach { sources[protocolName(it)] = "$PROTOCOL_LIST_OPERATION (already on your Logitech account)" }
    val notOnAccount = needNames - protocols.map { protocolName(it) }.toSet()
    notOnAccount.filter { it in BUILTIN_HUB_PROTOCOL_NAMES }.sorted()
        .forEach { sources[it] = "built into the Melodious hub, nothing to fetch" }
    val missing = notOnAccount - BUILTIN_HUB_PROTOCOL_NAMES
    if (missing.isNotEmpty() && match != null && globalDevice != null) {
        val (extra, addNote) = fetchProtocolsByAddingDevice(catalog, commands, match, globalDevice, missing, sleep, confirm, log)
        accountAdd = addNote
        val have = protocols.map { it["Id-"] }.toSet()
        for (p in extra) {
            if (p["Id-"] in have) continue
            protocols.add(p)
            sources[protocolName(p)] =
                "$SAVE_DEVICE_OPERATION then $PROTOCOL_LIST_OPERATION (device added to your Logitech account, then removed)"
        }
    }
    val found = protocols.map { protocolName(it) }.sorted()
    return protocols to note("ok", "${accountProtocols.size} protocol records on the account", found, ops, missing)
}

/** The account-list-only fetch, for callers that only have the two calls. Never adds a device. */
internal suspend fun fetchNeededProtocols(
    commands: JsonElement?,
    offered: suspend () -> Set<String>,
    accountList: suspend () -> List<JsonObject>,
): Pair<List<JsonObject>, JsonObject> = fetchNeededProtocols(object : CatalogAccountApi {
    override suspend fun operations() = offered().associateWith { CatalogOperation(it, "", "") }
    override suspend fun protocolList() = accountList()
    override suspend fun accountDevices(): List<JsonObject> = throw CatalogError("not available")
    override suspend fun household(): JsonElement? = throw CatalogError("not available")
    override val accountId = ""
    override suspend fun saveDevice(device: JsonObject): JsonElement? = throw CatalogError("not available")
    override suspend fun deleteDevices(ids: List<Long>): JsonElement = throw CatalogError("not available")
}, commands)
