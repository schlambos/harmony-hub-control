package app.melodious.protocol.catalog

import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import okhttp3.Interceptor
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Protocol
import okhttp3.Request
import okhttp3.Response
import okhttp3.ResponseBody.Companion.toResponseBody
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException

class CatalogHttpTest {

    @Test
    fun `transport refuses unexpected endpoints before any request`(): Unit = runBlocking {
        val http = OkHttpCatalogHttp()
        assertThrows(CatalogError::class.java) {
            runBlocking {
                http.postJson("https://untrusted.example/", buildJsonObject { }, bearer = "fixture")
            }
        }
        assertThrows(CatalogError::class.java) {
            runBlocking { http.postForm("http://accounts.logi.com/identity/oauth2/token", emptyMap()) }
        }
        assertThrows(CatalogError::class.java) {
            runBlocking { http.get("https://lb-svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json2/SearchGlobalDevices") }
        }
    }

    @Test
    fun `catalog host fallback tries own host then the rest, says plainly when all are dead, refuses foreign hosts`(): Unit = runBlocking {
        assertEquals(
            listOf("svcs.myharmony.com", "cf-svcs.myharmony.com", "lb-svcs.myharmony.com"),
            CATALOG_HOSTS,
        )
        assertEquals(
            listOf(
                "https://lb-svcs.myharmony.com/a/b?x=1",
                "https://svcs.myharmony.com/a/b?x=1",
                "https://cf-svcs.myharmony.com/a/b?x=1",
            ),
            catalogHostCandidates("https://lb-svcs.myharmony.com/a/b?x=1"),
        )
        assertEquals(
            listOf("https://untrusted.example/a"),
            catalogHostCandidates("https://untrusted.example/a"),
        )

        fun responding(seen: MutableList<String>, deadHosts: Set<String>): OkHttpCatalogHttp {
            val fake = OkHttpClient.Builder()
                .addInterceptor(Interceptor { chain ->
                    val request = chain.request()
                    seen.add(request.url.host)
                    if (request.url.host in deadHosts) throw IOException("dead host")
                    Response.Builder()
                        .request(request)
                        .protocol(Protocol.HTTP_1_1)
                        .code(200)
                        .message("OK")
                        .body("{}".toResponseBody("application/json".toMediaType()))
                        .build()
                })
                .build()
            return OkHttpCatalogHttp(fake)
        }

        val seen = mutableListOf<String>()
        val flaky = responding(seen, setOf("lb-svcs.myharmony.com"))
        flaky.postJson(
            "https://lb-svcs.myharmony.com/CompositeSecurityServices/Security.svc/json2/signin",
            buildJsonObject { },
            bearer = "fixture-bearer",
        )
        assertEquals(listOf("lb-svcs.myharmony.com", "svcs.myharmony.com"), seen)

        val deadSeen = mutableListOf<String>()
        val dead = responding(deadSeen, CATALOG_HOSTS.toSet())
        val gone = assertThrows(CatalogError::class.java) {
            runBlocking { dead.postJson(HARMONY_SIGNIN_URL, buildJsonObject { }, bearer = "fixture") }
        }
        assertEquals(SERVICE_GONE_MESSAGE, gone.message)
        assertEquals(listOf("svcs.myharmony.com", "cf-svcs.myharmony.com", "lb-svcs.myharmony.com"), deadSeen)

        // The new host is on the allowlist; a foreign host on a known path is not.
        assertThrows(CatalogError::class.java) {
            runBlocking {
                flaky.postJson(
                    "https://untrusted.example/CompositeSecurityServices/Security.svc/json2/signin",
                    buildJsonObject { },
                    bearer = "fixture",
                )
            }
        }
    }

    @Test
    fun `userinfo and changeclaims on accounts dot logi dot com are allowed, lookalikes are not`(): Unit = runBlocking {
        val seen = mutableListOf<Request>()
        val fake = OkHttpClient.Builder()
            .addInterceptor(Interceptor { chain ->
                val request = chain.request()
                seen.add(request)
                Response.Builder()
                    .request(request)
                    .protocol(Protocol.HTTP_1_1)
                    .code(200)
                    .message("OK")
                    .body("{}".toResponseBody("application/json".toMediaType()))
                    .build()
            })
            .build()
        val http = OkHttpCatalogHttp(fake)
        http.get("$USERINFO_URL?client_id=$DEFAULT_CLIENT_ID", bearer = "fixture-bearer", authenticated = true)
        assertEquals("Bearer fixture-bearer", seen[0].header("Authorization"))
        http.postJson(CHANGECLAIMS_URL, buildJsonObject { put("harmony_tou_accepted", true) }, bearer = "fixture-bearer")
        assertEquals(CHANGECLAIMS_URL, seen[1].url.toString())
        assertThrows(CatalogError::class.java) {
            runBlocking { http.get("$USERINFO_URL?client_id=$DEFAULT_CLIENT_ID", bearer = "fixture-bearer") }
        }
        assertThrows(CatalogError::class.java) {
            runBlocking { http.get("https://untrusted.example/identity/userinfo?client_id=$DEFAULT_CLIENT_ID", bearer = "fixture-bearer", authenticated = true) }
        }
        assertThrows(CatalogError::class.java) {
            runBlocking { http.postJson("https://untrusted.example/identity/changeclaims", buildJsonObject { }, bearer = "fixture") }
        }
    }

    @Test
    fun `forms encode, cookies stay scoped, and model check sends none`(): Unit = runBlocking {
        val seen = mutableListOf<Request>()
        val fake = OkHttpClient.Builder()
            .addInterceptor(Interceptor { chain ->
                val request = chain.request()
                seen.add(request)
                Response.Builder()
                    .request(request)
                    .protocol(Protocol.HTTP_1_1)
                    .code(200)
                    .message("OK")
                    .header("Set-Cookie", "session=fixture-cookie; Path=/")
                    .body("{}".toResponseBody("application/json".toMediaType()))
                    .build()
            })
            .build()
        val http = OkHttpCatalogHttp(fake)
        http.postForm(OAUTH_TOKEN_URL, mapOf("grant_type" to "authorization_code", "code" to "a +&b"))
        assertEquals("application/x-www-form-urlencoded", seen[0].header("Content-Type"))
        val formBody = okio.Buffer().also { seen[0].body!!.writeTo(it) }.readUtf8()
        val sentCode = formBody.split('&').first { it.startsWith("code=") }.substringAfter('=')
        assertEquals("a +&b", java.net.URLDecoder.decode(sentCode, "UTF-8"))

        http.postJson(HARMONY_SIGNIN_URL, buildJsonObject { }, bearer = "fixture-bearer")
        assertEquals(null, seen[1].header("Cookie"))

        http.postJson(
            "https://svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json2/SearchGlobalDevices",
            buildJsonObject { },
        )
        assertEquals("session=fixture-cookie", seen[2].header("Cookie"))

        http.get("$SEARCH_DEVICE_BASE_URL/manf/Sony/model/STR-DG720/iface/IR")
        assertEquals(null, seen[3].header("Cookie"))
        assertEquals(null, seen[3].header("Authorization"))

        // Unauthenticated GET to ProtocolList is refused; authenticated GET sends Cookie + Bearer.
        assertThrows(CatalogError::class.java) {
            runBlocking {
                http.get("https://svcs.myharmony.com/UserAccountDirectorPlatform/UserAccountDirector.svc/json2/Account/acct-1/ProtocolList")
            }
        }
        http.get(
            "https://svcs.myharmony.com/UserAccountDirectorPlatform/UserAccountDirector.svc/json2/Account/acct-1/ProtocolList",
            bearer = "fixture-bearer",
            extraHeaders = mapOf("x-logitech-api-version" to "1"),
            authenticated = true,
        )
        assertEquals("session=fixture-cookie", seen[4].header("Cookie"))
        assertEquals("Bearer fixture-bearer", seen[4].header("Authorization"))
        assertEquals("1", seen[4].header("x-logitech-api-version"))
    }
}
