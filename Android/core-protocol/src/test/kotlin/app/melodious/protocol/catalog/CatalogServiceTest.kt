package app.melodious.protocol.catalog

import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import okhttp3.HttpUrl.Companion.toHttpUrl
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

private class FakeTokenStore(var stored: CatalogTokens? = null) : TokenStore {
    override fun load(): CatalogTokens? = stored
    override fun save(tokens: CatalogTokens) { stored = tokens }
    override fun clear() { stored = null }
}

/**
 * Signin succeeds only for [accepted] bearer tokens; the token endpoint
 * answers refresh and exchange grants with fixed tokens.
 */
private class FakeHttp(
    private val accepted: Set<String>,
    private val refreshStatus: Int = 200,
    private val signinStatus: Int = 401,
    val order: MutableList<String> = mutableListOf(),
) : CatalogHttp {
    var signinCalls = 0
    var refreshCalls = 0
    var exchangeCalls = 0

    override suspend fun get(url: String): CatalogHttpResponse =
        throw AssertionError("unexpected GET $url")

    override suspend fun postJson(
        url: String,
        payload: JsonElement,
        bearer: String?,
        extraHeaders: Map<String, String>,
    ): CatalogHttpResponse {
        assertEquals(HARMONY_SIGNIN_URL, url)
        signinCalls++
        order.add("signin:$bearer")
        return if (bearer in accepted) {
            CatalogHttpResponse(200, buildJsonObject { put("AccountId", "fixture-account") })
        } else {
            CatalogHttpResponse(signinStatus, buildJsonObject { })
        }
    }

    override suspend fun postForm(url: String, fields: Map<String, String>): CatalogHttpResponse {
        assertEquals(OAUTH_TOKEN_URL, url)
        return when (fields["grant_type"]) {
            "refresh_token" -> {
                refreshCalls++
                order.add("refresh:${fields["refresh_token"]}")
                if (refreshStatus != 200) {
                    CatalogHttpResponse(refreshStatus, buildJsonObject { put("error", "invalid_grant") })
                } else {
                    CatalogHttpResponse(200, buildJsonObject {
                        put("access_token", "refreshed-acc")
                        put("id_token", "refreshed-id")
                        put("refresh_token", "refreshed-ref")
                    })
                }
            }
            else -> {
                exchangeCalls++
                order.add("exchange")
                CatalogHttpResponse(200, buildJsonObject {
                    put("access_token", "prompt-acc")
                    put("id_token", "prompt-id")
                    put("refresh_token", "prompt-ref")
                })
            }
        }
    }

    override fun clearCookies() { order.add("clearCookies") }
}

private fun callbackLauncher(order: MutableList<String>): SignInLauncher =
    object : SignInLauncher {
        override suspend fun launch(authorizeUrl: String): SignInLaunchResult {
            order.add("prompt")
            val state = authorizeUrl.toHttpUrl().queryParameter("state")
            return SignInLaunchResult.Returned(
                "com.logitech.harmony://lidsoauth?code=prompt-code&state=$state"
            )
        }
    }

/** Browser sign-in whose userinfo answer and Harmony sign-in are stubbed for the terms check. */
private class TouFakeHttp(
    private val userinfoStatus: Int = 200,
    private val userinfoPayload: JsonElement? = buildJsonObject { put("harmony_tou_accepted", false) },
    private val userinfoThrows: Boolean = false,
    val order: MutableList<String> = mutableListOf(),
) : CatalogHttp {
    var signinBody: JsonElement? = null
    var claimBody: JsonElement? = null

    override suspend fun get(url: String): CatalogHttpResponse =
        throw AssertionError("unexpected GET $url")

    override suspend fun get(
        url: String,
        bearer: String?,
        extraHeaders: Map<String, String>,
        authenticated: Boolean,
    ): CatalogHttpResponse {
        assertEquals("$USERINFO_URL?client_id=$DEFAULT_CLIENT_ID", url)
        assertEquals("prompt-acc", bearer)
        assertTrue(authenticated)
        order.add("userinfo")
        if (userinfoThrows) throw java.io.IOException("network down")
        return CatalogHttpResponse(userinfoStatus, userinfoPayload)
    }

    override suspend fun postJson(
        url: String,
        payload: JsonElement,
        bearer: String?,
        extraHeaders: Map<String, String>,
    ): CatalogHttpResponse {
        assertEquals("prompt-acc", bearer)
        return when (url) {
            CHANGECLAIMS_URL -> {
                claimBody = payload
                order.add("changeclaims")
                CatalogHttpResponse(200, buildJsonObject { })
            }
            HARMONY_SIGNIN_URL -> {
                signinBody = payload
                order.add("signin")
                CatalogHttpResponse(200, buildJsonObject { put("AccountId", "fixture-account") })
            }
            else -> throw AssertionError("unexpected POST $url")
        }
    }

    override suspend fun postForm(url: String, fields: Map<String, String>): CatalogHttpResponse {
        assertEquals(OAUTH_TOKEN_URL, url)
        order.add("exchange")
        return CatalogHttpResponse(200, buildJsonObject {
            put("access_token", "prompt-acc")
            put("id_token", "prompt-id")
            put("refresh_token", "prompt-ref")
        })
    }

    override fun clearCookies() { order.add("clearCookies") }
}

class CatalogServiceTest {

    @Test
    fun `saved tokens sign in without refresh or prompt, and status never networks`(): Unit = runBlocking {
        val http = FakeHttp(accepted = setOf("saved-acc"))
        val store = FakeTokenStore(CatalogTokens("saved-acc", "saved-id", "saved-ref"))
        val service = CatalogService(http, store, callbackLauncher(http.order))
        assertTrue(service.signIn().signedIn)
        assertEquals(listOf("signin:saved-acc"), http.order)
        http.order.clear()
        assertTrue(service.status().signedIn)
        assertEquals(emptyList<String>(), http.order)
    }

    @Test
    fun `saved failure refreshes once, saves, and signs in without prompting`(): Unit = runBlocking {
        val http = FakeHttp(accepted = setOf("refreshed-acc"))
        val store = FakeTokenStore(CatalogTokens("stale-acc", "stale-id", "stale-ref"))
        val service = CatalogService(http, store, callbackLauncher(http.order))
        assertTrue(service.signIn().signedIn)
        assertEquals(
            listOf("signin:stale-acc", "refresh:stale-ref", "signin:refreshed-acc"),
            http.order,
        )
        assertEquals("refreshed-acc", store.stored?.accessToken)
        assertEquals(1, http.refreshCalls)
    }

    @Test
    fun `failed refresh prompts once and a refused prompt sign-in never loops`(): Unit = runBlocking {
        val http = FakeHttp(accepted = emptySet(), refreshStatus = 400, signinStatus = 403)
        val store = FakeTokenStore(CatalogTokens("dead-acc", "dead-id", "dead-ref"))
        val service = CatalogService(http, store, callbackLauncher(http.order))
        val error = assertThrows(CatalogError::class.java) {
            runBlocking { service.signIn() }
        }
        // The prompt sign-in already ran, so the refusal must not promise
        // it will run next (#607); it points at Logitech/the account instead.
        assertEquals(
            "Logitech refused the sign-in; this is on Logitech's side or your account. " +
                "Check you can sign in at https://www.logitech.com/my-account, then try again later (HTTP 403)",
            error.message,
        )
        assertFalse(error.message!!.contains("will run next"))
        assertFalse(error.message!!.contains("bootstrap"))
        assertEquals(
            listOf("signin:dead-acc", "refresh:dead-ref", "prompt", "exchange", "signin:prompt-acc", "clearCookies"),
            http.order,
        )
        assertEquals(1, http.refreshCalls)
        assertEquals(1, http.exchangeCalls)
        assertFalse(service.status().signedIn)
    }

    @Test
    fun `a refused saved sign-in keeps the browser hint and a refused renewal says sign in again`(): Unit = runBlocking {
        // Saved sign-in refused: the browser sign-in really does run next
        // (ensureSession falls through to it), so the current hint stays.
        val http = FakeHttp(accepted = emptySet(), refreshStatus = 403, signinStatus = 403)
        val savedError = assertThrows(CatalogError::class.java) {
            runBlocking {
                harmonySignin(http, CatalogTokens("saved-acc", "saved-id", "saved-ref"))
            }
        }
        assertEquals(
            "Harmony rejected the bootstrap: HTTP 403 -- the saved sign-in may have expired; " +
                "the browser sign-in will run next",
            savedError.message,
        )

        // Renewal refusal (CatalogOAuth's rejectedMessage): checked for the
        // same #607 mistake. It never promises a browser step that already
        // ran -- both callers swallow this error (ensureSession falls
        // through to the browser sign-in, the retry path replaces it), and
        // "sign in again" is the right advice either way.
        val renewalError = assertThrows(CatalogError::class.java) {
            runBlocking {
                oauthRefresh(http, CatalogTokens("saved-acc", "saved-id", "saved-ref"))
            }
        }
        assertEquals(
            "Logitech rejected the renewal: HTTP 403 -- the saved sign-in may have expired; sign in again",
            renewalError.message,
        )
    }

    @Test
    fun `a refused sign-in after the browser step points at Logitech's live account page`(): Unit = runBlocking {
        // https://accounts.logi.com answers 404 (checked 2026-12-16); the
        // account page that opens is https://www.logitech.com/my-account.
        val error = assertThrows(CatalogError::class.java) {
            runBlocking {
                harmonySignin(
                    FakeHttp(accepted = emptySet(), signinStatus = 403),
                    CatalogTokens("fresh-acc", "fresh-id"),
                    afterBrowserSignIn = true,
                )
            }
        }
        assertTrue(
            error.message!!.contains(
                "sign in at https://www.logitech.com/my-account, then try again later (HTTP 403)"
            )
        )
        assertFalse(error.message!!.contains("accounts.logi.com"))
    }

    @Test
    fun `unaccepted terms are offered before sign-in and accepting signs in with the access token only`(): Unit = runBlocking {
        val http = TouFakeHttp()
        val service = CatalogService(
            http, FakeTokenStore(), callbackLauncher(http.order),
            confirmTouAccept = { touUrl ->
                assertEquals(HARMONY_TOU_URL, touUrl)
                http.order.add("offer")
                true
            },
        )
        assertTrue(service.signIn().signedIn)
        assertEquals(listOf("prompt", "exchange", "userinfo", "offer", "changeclaims", "signin"), http.order)
        assertEquals(
            buildJsonObject {
                put("harmony_data_consent", kotlinx.serialization.json.JsonPrimitive(false))
                put("harmony_optin_accepted", kotlinx.serialization.json.JsonPrimitive(false))
                put("harmony_tou_accepted", kotlinx.serialization.json.JsonPrimitive(true))
                put("client_id", DEFAULT_CLIENT_ID)
            },
            http.claimBody,
        )
        // The id_token is deleted, as in Logitech's app: access token only.
        assertEquals(
            buildJsonObject { put("access_token", "prompt-acc") },
            http.signinBody,
        )
    }

    @Test
    fun `refusing the terms stops the sign-in with a plain message and never signs in`(): Unit = runBlocking {
        val http = TouFakeHttp()
        val service = CatalogService(
            http, FakeTokenStore(), callbackLauncher(http.order),
            confirmTouAccept = { false },
        )
        val error = assertThrows(CatalogError::class.java) {
            runBlocking { service.signIn() }
        }
        assertEquals(
            "Logitech's Harmony terms need accepting before device codes can be downloaded. " +
                "You can accept them here or in Logitech's Harmony app.",
            error.message,
        )
        assertEquals(listOf("prompt", "exchange", "userinfo", "clearCookies"), http.order)
    }

    @Test
    fun `accepted terms go straight through and a failed userinfo call falls back to the old flow`(): Unit = runBlocking {
        for (http in listOf(
            TouFakeHttp(userinfoPayload = buildJsonObject { put("harmony_tou_accepted", true) }),
            TouFakeHttp(userinfoStatus = 500, userinfoPayload = buildJsonObject { }),
            TouFakeHttp(userinfoThrows = true),
        )) {
            val service = CatalogService(
                http, FakeTokenStore(), callbackLauncher(http.order),
                confirmTouAccept = { throw AssertionError("should not be offered") },
            )
            assertTrue(service.signIn().signedIn)
            assertEquals(
                buildJsonObject {
                    put("access_token", "prompt-acc")
                    put("id_token", "prompt-id")
                },
                http.signinBody,
            )
        }
    }

    @Test
    fun `cancelled sign-in leaves the user signed out with no error`(): Unit = runBlocking {
        val http = FakeHttp(accepted = emptySet())
        val service = CatalogService(http, FakeTokenStore(), object : SignInLauncher {
            override suspend fun launch(authorizeUrl: String): SignInLaunchResult =
                SignInLaunchResult.Cancelled
        })
        assertFalse(service.signIn().signedIn)
        assertFalse(service.status().signedIn)
        assertEquals(0, http.signinCalls)
    }

    @Test
    fun `concurrent sign-ins coalesce and sign-out after an in-flight sign-in wins`(): Unit = runBlocking {
        val http = FakeHttp(accepted = setOf("saved-acc", "prompt-acc"))
        val store = FakeTokenStore(CatalogTokens("saved-acc", "saved-id", "saved-ref"))
        val service = CatalogService(http, store, callbackLauncher(http.order))
        val results = listOf(async { service.signIn() }, async { service.signIn() }, async { service.signIn() })
            .awaitAll()
        assertTrue(results.all { it.signedIn })
        assertEquals(1, http.signinCalls)

        // Sign-out queued behind an in-flight interactive sign-in clears it.
        val entered = CompletableDeferred<Unit>()
        val release = CompletableDeferred<Unit>()
        val http2 = FakeHttp(accepted = setOf("prompt-acc"))
        val store2 = FakeTokenStore()
        val slow = object : SignInLauncher {
            override suspend fun launch(authorizeUrl: String): SignInLaunchResult {
                val state = authorizeUrl.toHttpUrl().queryParameter("state")
                entered.complete(Unit)
                release.await()
                return SignInLaunchResult.Returned(
                    "com.logitech.harmony://lidsoauth?code=c&state=$state"
                )
            }
        }
        val service2 = CatalogService(http2, store2, slow)
        val pending = async { service2.signIn() }
        withTimeout(5_000) { entered.await() }
        val signOut = async { service2.signOut() }
        release.complete(Unit)
        assertTrue(withTimeout(5_000) { pending.await() }.signedIn)
        withTimeout(5_000) { signOut.await() }
        assertFalse(service2.status().signedIn)
    }
}
