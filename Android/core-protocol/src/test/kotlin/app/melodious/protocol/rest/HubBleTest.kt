package app.melodious.protocol.rest

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

private fun bleJson(text: String) = Json.parseToJsonElement(text).jsonObject

class HubBleTest {

    @Test
    fun `a hub lists ble-devices only when codex_ble is bound on hci1`() {
        assertTrue(hubSupportsBle(bleJson("""{"features":["activity-save","ble-devices"]}""")))
        assertFalse(hubSupportsBle(bleJson("""{"features":["activity-save","night-mode"]}""")))
        assertFalse(hubSupportsBle(bleJson("""{"features":[]}""")))
        assertFalse(hubSupportsBle(bleJson("""{"version":"2.5.0"}""")))
        assertFalse(hubSupportsBle(null))
        assertFalse(hubSupportsBle(bleJson("""{"features":[1,{"ble-devices":true}]}""")))
    }

    @Test
    fun `the enable answer is read, and anything unsure is unsupported`() {
        assertEquals(
            HubBleEnable(true, true, true),
            parseHubBleEnable(bleJson("""{"ok":true,"supported":true,"enabled":true,"bound":true}""")),
        )
        assertEquals(
            HubBleEnable(true, false, false),
            parseHubBleEnable(bleJson("""{"ok":true,"supported":true,"enabled":false,"bound":false}""")),
        )
        // a stock 2.6.31 hub: shown disabled with "Needs the newer hub kernel", never hidden
        assertEquals(HubBleEnable.Unsupported, parseHubBleEnable(bleJson("""{"ok":true,"supported":false,"enabled":true,"bound":true}""")))
        assertEquals(HubBleEnable.Unsupported, parseHubBleEnable(bleJson("""{"ok":true}""")))
        assertEquals(HubBleEnable.Unsupported, parseHubBleEnable(bleJson("""{"supported":"true"}""")))
        assertEquals(HubBleEnable.Unsupported, parseHubBleEnable(null))
    }

    @Test
    fun `scan and bond payloads parse defensively`() {
        val devices = parseBleScanDevices(
            bleJson(
                """{"ok":true,"devices":[
                   {"address":"22:33:44:55:66:77","addrType":1,"name":"TV","rssi":-42},
                   {"address":"AA:BB:CC:DD:EE:FF"},
                   {"name":"no address"}]}"""
            )
        )
        assertEquals(2, devices.size)
        assertEquals(BleScanDevice("22:33:44:55:66:77", 1, "TV", -42), devices[0])
        assertNull(devices[1].rssi)
        assertEquals(emptyList<BleScanDevice>(), parseBleScanDevices(null))

        val bonds = parseBleBonds(
            bleJson("""{"ok":true,"bonds":[{"address":"22:33:44:55:66:77","addrType":1,"secureConnections":true}]}""")
        )
        assertEquals(listOf(BleBond("22:33:44:55:66:77", 1, true)), bonds)
        assertEquals(emptyList<BleBond>(), parseBleBonds(null))
    }

    @Test
    fun `a BLE address becomes the Lua writer id`() {
        assertEquals("bleaabbccddeeff", bleDeviceEntity("AA:BB:CC:DD:EE:FF"))
        assertEquals("ble223344556677", bleDeviceEntity("22:33:44:55:66:77"))
        assertNull(bleDeviceEntity("not-an-address"))
        assertNull(bleDeviceEntity(""))
    }
}
