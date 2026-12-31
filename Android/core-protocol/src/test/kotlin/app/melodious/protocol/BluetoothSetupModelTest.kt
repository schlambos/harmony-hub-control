package app.melodious.protocol

import app.melodious.protocol.model.BluetoothSetup
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * #287: Android's Bluetooth setup must offer the same five hub profiles as the
 * web page, use the name the hub advertises, and send the same form fields.
 */
class BluetoothSetupModelTest {
    @Test
    fun `profile list matches the web page`() {
        assertEquals(
            listOf(
                "btkeyboard" to "Standard keyboard (Android TV / SHIELD)",
                "btkeyboard-nexus" to "Nexus Player keyboard",
                "fire" to "Fire TV / media keys",
                "ps3" to "PlayStation 3",
                "wii" to "Nintendo Wii",
            ),
            BluetoothSetup.profiles.map { it.type to it.label },
        )
        assertEquals("Nexus Player keyboard", BluetoothSetup.labelFor("btkeyboard-nexus"))
        assertEquals("mystery", BluetoothSetup.labelFor("mystery"))
        assertTrue(BluetoothSetup.isSupported("fire"))
        assertFalse(BluetoothSetup.isSupported("mouse"))
    }

    @Test
    fun `pairing name is the one the hub advertises`() {
        assertEquals("Harmony Keyboard", BluetoothSetup.DEFAULT_PAIRING_NAME)
        assertEquals(
            mapOf(
                "action" to "pairing_on",
                "name" to "Harmony Keyboard",
                "type" to "btkeyboard",
            ),
            BluetoothSetup.pairingOnFields("  ", "btkeyboard"),
        )
        assertEquals(
            mapOf(
                "action" to "pairing_on",
                "name" to "Living room",
                "type" to "wii",
            ),
            BluetoothSetup.pairingOnFields(" Living room ", "wii"),
        )
        assertEquals(mapOf("action" to "pairing_off"), BluetoothSetup.pairingOffFields())
    }

    @Test
    fun `find and connect fields match the web page`() {
        assertEquals(
            mapOf("action" to "scan", "timeout" to "8"),
            BluetoothSetup.scanFields(ble = true, timeoutSeconds = 8),
        )
        assertEquals(mapOf("action" to "classic_scan"), BluetoothSetup.scanFields(ble = false, timeoutSeconds = 8))
        assertEquals(mapOf("action" to "scan", "timeout" to "20"), BluetoothSetup.scanFields(ble = true, timeoutSeconds = 99))
        assertEquals(mapOf("action" to "scan", "timeout" to "1"), BluetoothSetup.scanFields(ble = true, timeoutSeconds = 0))
        assertEquals(
            mapOf(
                "action" to "connect",
                "type" to "btkeyboard-nexus",
                "bdaddr" to "AA:BB:CC:DD:EE:FF",
                "pin" to "0000",
            ),
            BluetoothSetup.connectFields("btkeyboard-nexus", " aa:bb:cc:dd:ee:ff ", "0000"),
        )
        assertEquals(
            mapOf("action" to "connect", "type" to "fire", "bdaddr" to "AA:BB:CC:DD:EE:FF"),
            BluetoothSetup.connectFields("fire", "AA:BB:CC:DD:EE:FF", ""),
        )
        assertEquals(
            mapOf("action" to "disconnect", "type" to "ps3", "bdaddr" to "AA:BB:CC:DD:EE:FF"),
            BluetoothSetup.disconnectFields("ps3", "AA:BB:CC:DD:EE:FF"),
        )
        assertEquals(mapOf("action" to "disconnect", "type" to "ps3"), BluetoothSetup.disconnectFields("ps3", ""))
    }

    @Test
    fun `report and saved device fields match the web page`() {
        assertEquals(
            mapOf(
                "action" to "report",
                "type" to "btkeyboard",
                "code" to "enter",
                "gapMs" to "35",
            ),
            BluetoothSetup.reportFields("btkeyboard", "enter", gapMs = 35, bdaddr = ""),
        )
        assertEquals(
            mapOf(
                "action" to "report",
                "type" to "btkeyboard",
                "code" to "achome",
                "gapMs" to "5000",
                "bdaddr" to "AA:BB:CC:DD:EE:FF",
            ),
            BluetoothSetup.reportFields("btkeyboard", "achome", gapMs = 99999, bdaddr = "aa:bb:cc:dd:ee:ff"),
        )
        assertEquals(
            mapOf(
                "name" to "Living room TV",
                "type" to "btkeyboard",
                "bdaddr" to "AA:BB:CC:DD:EE:FF",
                "pressMs" to "5",
            ),
            BluetoothSetup.saveDeviceFields(" Living room TV ", "btkeyboard", " aa:bb:cc:dd:ee:ff "),
        )
        assertEquals(
            mapOf(
                "name" to "Projector",
                "type" to "btkeyboard",
                "bdaddr" to "AA:BB:CC:DD:EE:FF",
                "pressMs" to "500",
                "deviceId" to "bt_1",
            ),
            BluetoothSetup.saveDeviceFields("Projector", "btkeyboard", "AA:BB:CC:DD:EE:FF", pressMs = 9999, deviceId = "bt_1"),
        )
        assertEquals(5, BluetoothSetup.clampPressMs(1))
        assertEquals(120, BluetoothSetup.clampPressMs(120))
        assertEquals(500, BluetoothSetup.clampPressMs(9999))
        assertEquals(
            mapOf("deviceId" to "bt_1"),
            BluetoothSetup.deleteDeviceFields("bt_1"),
        )
        assertEquals(
            mapOf(
                "deviceId" to "bt_1",
                "name" to "Open YouTube",
                "delayMs" to "35",
                "script" to "TEXT youtube\nKEY enter",
            ),
            BluetoothSetup.saveCommandFields("bt_1", " Open YouTube ", "TEXT youtube\nKEY enter", 1),
        )
        assertEquals(
            mapOf("deviceId" to "bt_1", "command" to "Open YouTube"),
            BluetoothSetup.deleteCommandFields("bt_1", "Open YouTube"),
        )
        assertEquals(
            mapOf("deviceId" to "bt_1", "command" to "Open YouTube"),
            BluetoothSetup.sendSavedCommandFields("bt_1", "Open YouTube"),
        )
        assertEquals(
            mapOf("deviceId" to "bt_1", "publish" to "1"),
            BluetoothSetup.harmonyDeviceFields("bt_1", publish = true),
        )
        assertTrue(BluetoothSetup.isValidName("Harmony Keyboard"))
        assertFalse(BluetoothSetup.isValidName("Bad/name"))
        assertFalse(BluetoothSetup.isValidName("a".repeat(49)))
        assertTrue(BluetoothSetup.isValidScript("TEXT hi\nKEY enter"))
        assertFalse(BluetoothSetup.isValidScript(""))
        assertFalse(BluetoothSetup.isValidScript("bad\u0000script"))
        assertFalse(BluetoothSetup.isValidScript("a".repeat(2048)))
    }

    @Test
    fun `a command's own press duration is optional and capped at 1500`() {
        assertEquals(0, BluetoothSetup.clampCommandPressMs(0))
        assertEquals(0, BluetoothSetup.clampCommandPressMs(-1))
        assertEquals(5, BluetoothSetup.clampCommandPressMs(1))
        assertEquals(600, BluetoothSetup.clampCommandPressMs(600))
        assertEquals(1500, BluetoothSetup.clampCommandPressMs(9999))
        assertEquals(null, BluetoothSetup.saveCommandFields("bt_1", "A", "select", 35)["pressMs"])
        assertEquals("0", BluetoothSetup.saveCommandFields("bt_1", "A", "select", 35, pressMs = 0)["pressMs"])
    }
}
