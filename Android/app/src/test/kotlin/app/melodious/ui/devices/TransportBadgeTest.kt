package app.melodious.ui.devices

import app.melodious.protocol.model.DeviceCommand
import app.melodious.protocol.model.HubDevice
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class TransportBadgeTest {

    @Test
    fun `hub Bluetooth device gets Bluetooth badge label`() {
        val device = HubDevice(
            id = "39000020",
            name = "Nvidia Shield",
            transport = 64,
            autoDetectedId = "melodious-bt-39000020",
        )
        assertTrue(device.isHubBluetooth)
        assertFalse(device.isHomeAssistant)
        assertEquals("Bluetooth", transportBadgeLabel(device))
    }

    @Test
    fun `other device transports keep their badge labels`() {
        assertEquals(
            "BLE Wake",
            transportBadgeLabel(
                HubDevice(id = "1", name = "Switch 2", transport = 64, autoDetectedId = "melodious-switch2-1"),
            ),
        )
        assertEquals(
            "BLE Wake",
            transportBadgeLabel(
                HubDevice(id = "2", name = "Switch 2", transport = 32, autoDetectedId = "melodious-switch2-2"),
            ),
        )
        assertEquals(
            "Bluetooth",
            transportBadgeLabel(HubDevice(id = "3", name = "Apple TV", transport = 32)),
        )
        assertEquals(
            "LG webOS",
            transportBadgeLabel(
                HubDevice(id = "4", name = "LG TV", transport = 64, autoDetectedId = "melodious-webos-4"),
            ),
        )
        assertEquals(
            "Fire TV",
            transportBadgeLabel(
                HubDevice(id = "14", name = "Fire TV", manufacturer = "Amazon", transport = 64, autoDetectedId = "melodious-firetv-14"),
            ),
        )
        assertEquals(
            "Sonos",
            transportBadgeLabel(
                HubDevice(id = "15", name = "Kitchen Sonos", manufacturer = "Sonos", transport = 64, autoDetectedId = "melodious-sonos-15"),
            ),
        )
        assertEquals(
            "Sony Bravia",
            transportBadgeLabel(
                HubDevice(id = "15", name = "Sony Bravia TV", manufacturer = "Sony", transport = 64, autoDetectedId = "melodious-sony-15"),
            ),
        )
        assertEquals(
            "Enigma2",
            transportBadgeLabel(
                HubDevice(id = "15", name = "Living room", manufacturer = "Enigma2", transport = 64, autoDetectedId = "melodious-enigma2-15"),
            ),
        )
        assertEquals(
            "Denon",
            transportBadgeLabel(
                HubDevice(id = "15", name = "Cinema", manufacturer = "Denon", transport = 64, autoDetectedId = "melodious-denonavr-15"),
            ),
        )
        assertEquals(
            "HEOS",
            transportBadgeLabel(
                HubDevice(id = "16", name = "Living Room", manufacturer = "HEOS", transport = 64, autoDetectedId = "melodious-heos-16"),
            ),
        )
        assertEquals(
            "Xbox",
            transportBadgeLabel(
                HubDevice(id = "11", name = "Cinema Xbox", transport = 64, autoDetectedId = "melodious-xbox-11"),
            ),
        )
        assertEquals(
            "Wake on LAN",
            transportBadgeLabel(
                HubDevice(id = "14", name = "Living Room PC", transport = 64, autoDetectedId = "melodious-wol-14"),
            ),
        )
        assertEquals(
            "Home Assistant",
            transportBadgeLabel(
                HubDevice(id = "5", name = "Lamp", transport = 64, autoDetectedId = "melodious-ha-5"),
            ),
        )
        assertEquals(
            "Network",
            transportBadgeLabel(
                HubDevice(id = "6", name = "Sony TV", transport = 64, autoDetectedId = "melodious-androidtv-6"),
            ),
        )
        assertEquals(
            "IR",
            transportBadgeLabel(HubDevice(id = "7", name = "Receiver", transport = 1)),
        )
    }

    @Test
    fun `stock IP devices get the Network badge, not IR (#324)`() {
        // A Roku over TCP/IP: Transport 64, or 65 with an IR fallback like a Sony TV.
        assertEquals("Network", transportBadgeLabel(HubDevice(id = "8", name = "Roku 4", transport = 64)))
        assertEquals("Network", transportBadgeLabel(HubDevice(id = "9", name = "Roku 4", transport = 65)))
        // Network control carried on the commands alone.
        val ipCommands = HubDevice(
            id = "10",
            name = "Roku 4",
            transport = 1,
            commands = listOf(DeviceCommand(name = "Home", transportType = 64)),
        )
        assertTrue(ipCommands.isNetwork)
        assertEquals("Network", transportBadgeLabel(ipCommands))
        // IR commands keep an IR device IR; Bluetooth stays Bluetooth.
        val irCommands = HubDevice(
            id = "11",
            name = "Receiver",
            transport = 1,
            commands = listOf(DeviceCommand(name = "PowerOn"), DeviceCommand(name = "Mute", transportType = 1)),
        )
        assertFalse(irCommands.isNetwork)
        assertEquals("IR", transportBadgeLabel(irCommands))
        assertEquals("Bluetooth", transportBadgeLabel(HubDevice(id = "12", name = "Console", transport = 33)))
        // Home Assistant stays Home Assistant though it is IP.
        assertEquals(
            "Home Assistant",
            transportBadgeLabel(HubDevice(id = "13", name = "Lamp", transport = 64, manufacturer = "Home Assistant")),
        )
    }
}
