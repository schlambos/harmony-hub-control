package app.melodious.protocol.model

/**
 * Bluetooth keyboard setup, matching the web app's `#bluetooth` view and the
 * guards in `codex_webui.c` (`bt_type_allowed`, `safe_bt_name`, ...).
 *
 * The hub's default pairing name is "Harmony Keyboard" (the name the stock
 * engine advertises), not the app's product name.
 */
object BluetoothSetup {
    const val DEFAULT_PROFILE = "btkeyboard"
    const val DEFAULT_PAIRING_NAME = "Harmony Keyboard"

    data class Profile(val type: String, val label: String)

    val profiles: List<Profile> = listOf(
        Profile("btkeyboard", "Standard keyboard (Android TV / SHIELD)"),
        Profile("btkeyboard-nexus", "Nexus Player keyboard"),
        Profile("fire", "Fire TV / media keys"),
        Profile("ps3", "PlayStation 3"),
        Profile("wii", "Nintendo Wii"),
    )

    fun labelFor(type: String): String =
        profiles.firstOrNull { it.type == type }?.label ?: type

    data class KeyOption(val code: String, val label: String)

    /** The web Bluetooth page's keyboard quick keys (also sent by the hub). */
    val quickKeys: List<KeyOption> = listOf(
        KeyOption("directionup", "Up"),
        KeyOption("directiondown", "Down"),
        KeyOption("directionleft", "Left"),
        KeyOption("directionright", "Right"),
        KeyOption("enter", "Enter"),
        KeyOption("escape", "Back"),
        KeyOption("menu", "Menu"),
        KeyOption("home", "Home"),
        KeyOption("achome", "Home (TV)"),
        KeyOption("acback", "Back (TV)"),
        KeyOption("acmenu", "Menu (TV)"),
        KeyOption("acsearch", "Search (TV)"),
        KeyOption("acguide", "Guide (TV)"),
        KeyOption("acinfo", "Info (TV)"),
        KeyOption("acsettings", "Settings (TV)"),
        KeyOption("acexit", "Exit (TV)"),
        KeyOption("acvoice", "Voice (TV)"),
        KeyOption("acpanel", "Quick settings (TV)"),
        KeyOption("backspace", "Backspace"),
        KeyOption("space", "Space"),
        KeyOption("tab", "Tab"),
        KeyOption("delete", "Delete"),
        KeyOption("pageup", "Page Up"),
        KeyOption("pagedown", "Page Down"),
        KeyOption("insert", "Insert"),
        KeyOption("end", "End"),
        KeyOption("number1", "1"),
        KeyOption("number2", "2"),
        KeyOption("number3", "3"),
        KeyOption("number4", "4"),
        KeyOption("number5", "5"),
        KeyOption("number6", "6"),
        KeyOption("number7", "7"),
        KeyOption("number8", "8"),
        KeyOption("number9", "9"),
        KeyOption("number0", "0"),
        KeyOption("ctrll", "Ctrl+L"),
        KeyOption("alttab", "Alt+Tab"),
        KeyOption("altf4", "Alt+F4"),
        KeyOption("ctrlaltdelete", "Ctrl+Alt+Del"),
    )

    /** The web Bluetooth page's OK / media Consumer-page keys. */
    val tvKeys: List<KeyOption> = listOf(
        KeyOption("select", "OK"),
        KeyOption("playpause", "Play/Pause"),
        KeyOption("stop", "Stop"),
        KeyOption("rewind", "Rewind"),
        KeyOption("fastforward", "Fast forward"),
        KeyOption("previoustrack", "Previous"),
        KeyOption("nexttrack", "Next"),
        KeyOption("channelup", "Channel +"),
        KeyOption("channeldown", "Channel -"),
        KeyOption("mute", "Mute"),
        KeyOption("volumedown", "Volume -"),
        KeyOption("volumeup", "Volume +"),
        KeyOption("tvsleep", "Sleep"),
        KeyOption("tvpower", "Power"),
    )

    fun isSupported(type: String): Boolean = profiles.any { it.type == type }

    fun normalizeAddress(value: String): String = value.trim().uppercase()

    fun isValidAddress(value: String): Boolean {
        val s = value.trim()
        if (s.length != 17) return false
        for (i in 0 until 17) {
            val ch = s[i]
            when (i) {
                2, 5, 8, 11, 14 -> if (ch != ':') return false
                else -> if (ch !in '0'..'9' && ch !in 'a'..'f' && ch !in 'A'..'F') return false
            }
        }
        return true
    }

    /** Accept only what the hub accepts, so a bad address never reaches it. */
    fun isValidAddressOrBlank(value: String): Boolean =
        value.isBlank() || isValidAddress(value)

    fun isValidName(value: String): Boolean {
        val s = value.trim()
        return s.length in 1..48 && s.all { it.isLetterOrDigit() && it.code < 128 || it in " ._-" }
    }

    fun isValidPin(value: String): Boolean =
        value.length <= 16 && value.all { it in '0'..'9' }

    /** Keyboard script body (safe_bt_script_text): 1..2047 printable chars plus \\n \\r \\t. */
    fun isValidScript(value: String): Boolean {
        if (value.isEmpty() || value.length >= 2048) return false
        return value.all { ch ->
            val code = ch.code
            code != 127 && (code >= 32 || ch == '\n' || ch == '\r' || ch == '\t')
        }
    }

    fun clampScanTimeout(value: Int): Int = value.coerceIn(1, 20)

    /** The hub resets anything below 15 ms to its 35 ms default. */
    fun clampGapMs(value: Int): Int = when {
        value < 15 -> 35
        value > 5000 -> 5000
        else -> value
    }

    /** Key press duration: how long each key stays down. The hub defaults an
        absent value to 5 ms and clamps to 5..500 at load and at save. */
    fun clampPressMs(value: Int): Int = value.coerceIn(5, 500)

    /** One command's own press duration: 0 means the device's value,
        otherwise the hub clamps to 5..1500. */
    fun clampCommandPressMs(value: Int): Int = if (value <= 0) 0 else value.coerceIn(5, 1500)

    /* -- Request bodies, exactly as the web sends them -------------------- */

    fun pairingOnFields(name: String, type: String): Map<String, String> = linkedMapOf(
        "action" to "pairing_on",
        "name" to name.trim().ifEmpty { DEFAULT_PAIRING_NAME },
        "type" to type,
    )

    fun pairingOffFields(): Map<String, String> = mapOf("action" to "pairing_off")

    fun statusFields(): Map<String, String> = mapOf("action" to "status")

    fun adapterStatusFields(): Map<String, String> = mapOf("action" to "adapter_status")

    fun scanFields(ble: Boolean, timeoutSeconds: Int): Map<String, String> =
        if (ble) {
            linkedMapOf("action" to "scan", "timeout" to clampScanTimeout(timeoutSeconds).toString())
        } else {
            mapOf("action" to "classic_scan")
        }

    fun connectFields(type: String, address: String, pin: String): Map<String, String> = linkedMapOf(
        "action" to "connect",
        "type" to type,
        "bdaddr" to normalizeAddress(address),
    ).apply {
        if (pin.isNotBlank()) put("pin", pin.trim())
    }

    fun disconnectFields(type: String, address: String): Map<String, String> = linkedMapOf(
        "action" to "disconnect",
        "type" to type,
    ).apply {
        if (address.isNotBlank()) put("bdaddr", normalizeAddress(address))
    }

    fun reportFields(type: String, code: String, gapMs: Int, bdaddr: String): Map<String, String> = linkedMapOf(
        "action" to "report",
        "type" to type,
        "code" to code,
        "gapMs" to clampGapMs(gapMs).toString(),
    ).apply {
        if (bdaddr.isNotBlank()) put("bdaddr", normalizeAddress(bdaddr))
    }

    /** Saved device names use safe_label, which is looser than the pairing name. */
    fun isValidLabel(value: String): Boolean {
        if (value.isEmpty()) return false
        return value.all { it.code >= 32 && it.code != 127 && it != '"' && it != '\\' }
    }

    fun saveDeviceFields(
        name: String,
        type: String,
        address: String,
        pressMs: Int = 5,
        deviceId: String = "",
    ): Map<String, String> = linkedMapOf(
        "name" to name.trim(),
        "type" to type,
        "bdaddr" to normalizeAddress(address),
        "pressMs" to clampPressMs(pressMs).toString(),
    ).apply {
        if (deviceId.isNotBlank()) put("deviceId", deviceId)
    }

    fun deleteDeviceFields(deviceId: String): Map<String, String> =
        mapOf("deviceId" to deviceId)

    /** `/bt/command` (legacy hub form) — save or replace a keyboard script. */
    fun saveCommandFields(
        deviceId: String,
        name: String,
        script: String,
        delayMs: Int,
        oldName: String = "",
        pressMs: Int? = null,
    ): Map<String, String> = linkedMapOf(
        "deviceId" to deviceId,
        "name" to name.trim(),
        "delayMs" to clampGapMs(delayMs).toString(),
        "script" to script,
    ).apply {
        if (oldName.isNotBlank()) put("oldName", oldName)
        if (pressMs != null) put("pressMs", clampCommandPressMs(pressMs).toString())
    }

    fun deleteCommandFields(deviceId: String, command: String): Map<String, String> =
        mapOf("deviceId" to deviceId, "command" to command)

    fun sendSavedCommandFields(deviceId: String, command: String): Map<String, String> =
        mapOf("deviceId" to deviceId, "command" to command)

    fun harmonyDeviceFields(deviceId: String, publish: Boolean): Map<String, String> =
        mapOf("deviceId" to deviceId, "publish" to if (publish) "1" else "0")
}