package app.melodious.protocol.model

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** The restore plan and checks, case for case with the web app's `backup-model.js`. */
class OwnerBundlePlanTest {
    private fun bundle(hubId: String?, extra: String = "", top: String = ""): String {
        val source = hubId?.let { """"source":{"hubId":"$it"},""" }.orEmpty()
        return """{"format":"harmony-owner-bundle-v3","formatVersion":3,$source$top"files":{""" +
            """"DeviceList.json":"{\"DevicesWithFeatures\":[]}"$extra}}"""
    }

    private val accountFiles = ""","account/preferences":"{}","account/policymgr.json":"{}""""
    private val bluetooth = ""","bt-devices.json":"{\"devices\":[]}""""

    @Test
    fun `a backup from this hub restores everything and offers no account option`() {
        val plan = OwnerBundleRestore.describe(bundle("15390924", bluetooth + accountFiles), "15390924")!!
        assertEquals(OwnerBundleRestore.SAME_HUB, plan.relation)
        assertEquals(3, plan.version)
        assertTrue(plan.restore.contains("Wi-Fi"))
        assertTrue(plan.restore.contains("Bluetooth devices"))
        assertTrue(plan.restore.contains("Logitech account files"))
        assertTrue("nothing is skipped", plan.skip.isEmpty())
        assertFalse(plan.offersAccounts(devicesOnly = false))
        assertTrue(plan.headline.contains("taken on this hub"))
    }

    @Test
    fun `a backup from another hub skips Wi-Fi, Bluetooth and, unasked, the account files`() {
        val plan = OwnerBundleRestore.describe(bundle("99", bluetooth + accountFiles), "15390924")!!
        assertEquals(OwnerBundleRestore.OTHER_HUB, plan.relation)
        assertEquals("99", plan.sourceId)
        assertEquals(
            listOf(
                "Wi-Fi: this hub keeps its own network",
                "Bluetooth devices: pairings do not transfer between hubs",
                "Logitech account files (turn on the option below to bring them)",
            ),
            plan.skip,
        )
        assertFalse(plan.restore.any { it.startsWith("Logitech account files") })
        assertTrue(plan.offersAccounts(devicesOnly = false))
        assertTrue(plan.headline.contains("different hub (99)"))
    }

    @Test
    fun `the account option moves the account files from skipped to restored`() {
        val plan = OwnerBundleRestore.describe(bundle("99", accountFiles), "15390924", accounts = true)!!
        assertTrue(plan.restore.any { it.startsWith("Logitech account files (this hub keeps its own id") })
        assertEquals(listOf("Wi-Fi: this hub keeps its own network"), plan.skip)
    }

    @Test
    fun `another hub's backup without account files offers no account option`() {
        val plan = OwnerBundleRestore.describe(bundle("99"), "15390924")!!
        assertFalse(plan.hasAccountFiles)
        assertFalse(plan.offersAccounts(devicesOnly = false))
    }

    @Test
    fun `a backup taken with web sign-in off names the missing account files`() {
        val plan = OwnerBundleRestore.describe(
            bundle("15390924", top = """"accountFiles":"omitted-signin-off","""), "15390924",
        )!!
        assertTrue(plan.accountFilesOmitted)
        assertEquals(listOf("Logitech account files (not in this backup)"), plan.skip)
    }

    @Test
    fun `devices only restores the three lists and skips the rest`() {
        val plan = OwnerBundleRestore.describe(bundle("99", bluetooth + accountFiles), "15390924", devicesOnly = true)!!
        assertEquals(listOf("Devices, functions and protocols"), plan.restore)
        assertEquals(1, plan.skip.size)
        assertTrue(plan.skip[0].startsWith("Everything else"))
        assertFalse("the account option has no meaning for devices only", plan.offersAccounts(devicesOnly = true))
    }

    @Test
    fun `an older backup, or a hub that can't say its id, is unknown`() {
        assertEquals(OwnerBundleRestore.UNKNOWN, OwnerBundleRestore.describe(bundle(null), "15390924")!!.relation)
        assertEquals(OwnerBundleRestore.UNKNOWN, OwnerBundleRestore.describe(bundle("99"), "")!!.relation)
        val v1 = """{"format":"harmony-owner-bundle-v1","DeviceList.json":"{}","timezone.conf":"UTC"}"""
        val plan = OwnerBundleRestore.describe(v1, "15390924")!!
        assertEquals(1, plan.version)
        assertTrue("a flat v1 bundle is read without a files object", plan.restore.contains("Time zone"))
    }

    @Test
    fun `the extra settings are listed in one line`() {
        val plan = OwnerBundleRestore.describe(
            bundle("1", ""","timezone.conf":"UTC","two_screen.conf":"1","resources/favorites.json":"{}""""), "1",
        )!!
        assertTrue(
            plan.restore.contains("Time zone, two-screen and multi-remote settings, remote settings, favourites and backgrounds"),
        )
    }

    @Test
    fun `text that is not a JSON object has no plan`() {
        assertNull(OwnerBundleRestore.describe("not json", "1"))
        assertNull(OwnerBundleRestore.describe("[1,2]", "1"))
    }

    @Test
    fun `problem accepts a backup and refuses anything else`() {
        assertNull(OwnerBundleRestore.problem(bundle("1")))
        assertNull(OwnerBundleRestore.problem("  " + bundle("1", ""","cloud-blocker.conf":" Enabled\n"""") + "\n"))
        assertNotNull(OwnerBundleRestore.problem(""))
        assertNotNull(OwnerBundleRestore.problem("""{"DevicesWithFeatures":[]}"""))
        assertNotNull(OwnerBundleRestore.problem("""{"format":"harmony-owner-bundle-v3"}"""))
    }

    @Test
    fun `problem refuses a backup that would turn the cloud blocker off`() {
        for (value in listOf("0", "off", " Off\\n", "disabled", "allowed")) {
            val problem = OwnerBundleRestore.problem(bundle("1", ""","cloud-blocker.conf":"$value""""))
            assertTrue(value, problem.orEmpty().contains("cloud blocker off"))
        }
        assertTrue(
            OwnerBundleRestore.problem(bundle("1", ""","cloud-blocker.conf":"maybe"""")).orEmpty().contains("unknown"),
        )
    }

    @Test
    fun `problem refuses a backup over the hub's 2 MiB limit`() {
        val big = bundle("1", ""","pad":"${"x".repeat(OwnerBundleRestore.MAX_IMPORT_BYTES)}"""")
        assertTrue(OwnerBundleRestore.problem(big).orEmpty().contains("2 MiB"))
    }

    @Test
    fun `support reads raw import, the hub id and sign-in from the version answer`() {
        val version = Json.parseToJsonElement(
            """{"ok":true,"version":"2.6.0","features":["favorites","import-raw"],"hubId":"15390924","webuiAuthEnabled":false}""",
        ).jsonObject
        assertEquals(HubRestoreSupport(rawImport = true, hubId = "15390924", signInOn = false), OwnerBundleRestore.support(version))
        val old = Json.parseToJsonElement("""{"ok":true,"version":"2.5.0","features":["favorites"]}""").jsonObject
        assertEquals(HubRestoreSupport(rawImport = false, hubId = ""), OwnerBundleRestore.support(old))
        assertEquals(HubRestoreSupport(rawImport = false, hubId = ""), OwnerBundleRestore.support(null))
    }
}
