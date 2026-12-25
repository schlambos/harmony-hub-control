package app.melodious.protocol.model

import kotlinx.serialization.SerialName
import kotlinx.serialization.Serializable
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject

/**
 * Discovered or configured hub endpoint on the LAN.
 */
@Serializable
data class HubEndpoint(
    val name: String,
    val host: String,
    val webUiPort: Int = 8080,
    val hbusPort: Int = 8088,
    val hubId: String = "",
    val firmware: String = "",
    val isSimulated: Boolean = false,
    val basicAuthHeader: String? = null,
) {
    val baseUrl: String get() = "http://$host:$webUiPort"
    val hbusWsUrl: String
        get() = if (hubId.isNotBlank()) {
            "ws://$host:$hbusPort/?domain=svcs.myharmony.com&hubId=$hubId"
        } else {
            "ws://$host:$hbusPort/"
        }
}

/**
 * True when [other] is the same physical hub: its hubId when both sides know one, otherwise the
 * exact host:port. A hub that changed address via DHCP still matches by hubId.
 */
fun HubEndpoint.isSameHubAs(other: HubEndpoint): Boolean {
    if (hubId.isNotBlank() && other.hubId.isNotBlank()) return hubId == other.hubId
    return host == other.host && webUiPort == other.webUiPort
}

/**
 * Apply the saved settings belonging to this exact hub, and nothing else.
 *
 * Credentials are never taken from a different saved hub, even when only one hub is saved or the
 * caller passes a candidate built from discovery. Returns a copy whose [basicAuthHeader] is either
 * this hub's own saved credential or null.
 */
fun HubEndpoint.withSavedHubSettings(saved: HubEndpoint?): HubEndpoint {
    if (saved == null || !isSameHubAs(saved)) return copy(basicAuthHeader = null)
    return copy(
        // Same address keeps the saved port (SSDP answers on 8080 while the
        // user may have connected to another port). A hub seen at a new
        // address keeps the address it answered on.
        webUiPort = if (host == saved.host) saved.webUiPort else webUiPort,
        hubId = saved.hubId.ifBlank { hubId },
        basicAuthHeader = saved.basicAuthHeader,
    )
}

fun HubEndpoint.withSavedHubSettings(saved: List<HubEndpoint>): HubEndpoint =
    withSavedHubSettings(saved.firstOrNull { isSameHubAs(it) })

/**
 * Domain representation of a hub activity parsed from `/api/activity-config`.
 */
@Serializable
data class HubActivity(
    val id: String,
    val name: String,
    val displayName: String,
    val type: Int = 1,
    val activityOrder: Int = 0,
    val roles: List<HubRole> = emptyList(),
    /** The activity's ImageKey ("Activity/<name>.png"), or null. docs/REMOTE_IMAGES.md */
    val imageKey: String? = null,
) {
    val typeLabel: String
        get() = ACTIVITY_TYPE_LABELS[type] ?: "Activity"

    /** The name the hub stores this activity's own icon under, or null. */
    val imageName: String?
        get() = imageKey?.let { ACTIVITY_IMAGE_KEY.matchEntire(it)?.groupValues?.get(1) }
            ?.takeUnless { it.endsWith("_small") }

    companion object {
        private val ACTIVITY_IMAGE_KEY = Regex("""Activity/([A-Za-z0-9_-]{1,96})\.png""")

        val ACTIVITY_TYPE_LABELS = mapOf(
            1 to "Watch TV",
            2 to "Watch a movie",
            3 to "Play a game",
            4 to "Listen to music",
        )
    }
}

@Serializable
data class HubRole(
    val id: Int = 0,
    val deviceId: String,
    val roleType: String,
    val selectedInput: String? = null,
    val powerOnOrder: Int = 1,
    val powerOffOrder: Int = 1,
    val nextDevicePowerOnDelay: Int? = null,
)

@Serializable
data class HubDevice(
    val id: String,
    val name: String,
    val manufacturer: String = "",
    val model: String = "",
    val type: String = "",
    val transport: Int = 1,
    val btAddress: String = "",
    val isKeyboardAssociated: Boolean = false,
    val commands: List<DeviceCommand> = emptyList(),
    val inputs: List<String> = emptyList(),
    /** Input display name ("HDMI 2") -> command that selects it ("InputHdmi2"); empty when the hub lists no inputs. */
    val inputCommands: Map<String, String> = emptyMap(),
    /** The Home Assistant device key (the `{d}` token), or null for other devices. */
    val haKey: String? = null,
    /** `AutoDetectedDevice.Id`: `melodious-ha-…`, `melodious-androidtv-…`, `melodious-webos-…`, `melodious-roku-…`, `melodious-plugin-com.melodious.samsung:…`, `melodious-firetv-…`, `melodious-sonos-…`, `melodious-sony-…`, `melodious-enigma2-…`, `melodious-denonavr-…`, `melodious-heos-…`, `melodious-xbox-…`, `melodious-switch2-…`, `melodious-bt-…` or `melodious-ble-…` for the hub's IP devices. */
    val autoDetectedId: String = "",
) {
    /** Device.Transport is a bitmask: 1 IR, 32 Bluetooth HID, 64 IP (a Sony TV is 65, IP with an IR fallback). */
    val isBluetoothHid: Boolean get() = transport > 0 && transport and 32 != 0

    /** A network Android/Google TV the hub drives itself (an IP device, but not Home Assistant's). */
    val isNetworkTv: Boolean get() = autoDetectedId.startsWith("melodious-androidtv-")

    /** A native LG webOS TV the hub drives directly over the LAN via codex_webos. */
    val isWebOsTv: Boolean get() = autoDetectedId.startsWith("melodious-webos-")

    /** A Roku player or Roku TV the hub drives directly over the LAN via the com.melodious.roku plugin. */
    val isRokuTv: Boolean get() = autoDetectedId.startsWith("melodious-roku-")
    /** A Samsung Tizen TV the hub drives directly over the LAN (com.melodious.samsung plugin). */
    val isSamsungTv: Boolean get() = autoDetectedId.startsWith("melodious-plugin-com.melodious.samsung:")
    /** An Amazon Fire TV the hub drives directly over the LAN via the com.melodious.firetv plugin (ADB + on-device helper). */
    val isFireTv: Boolean get() = autoDetectedId.startsWith("melodious-firetv-")

    /** A Sonos speaker the hub drives directly over the LAN via the com.melodious.sonos plugin (local UPnP). */
    val isSonosSpeaker: Boolean get() = autoDetectedId.startsWith("melodious-sonos-")

    /** A Sony Bravia TV the hub drives directly over the LAN via the com.melodious.sony plugin (ScalarWebAPI + Wake-on-LAN). */
    val isSonyTv: Boolean get() = autoDetectedId.startsWith("melodious-sony-")

    /** An Enigma2 receiver the hub drives directly over the LAN via the com.melodious.enigma2 plugin (OpenWebif HTTP/HTTPS). */
    val isEnigma2Receiver: Boolean get() = autoDetectedId.startsWith("melodious-enigma2-")

    /** A Denon/Marantz receiver the hub drives directly over the LAN via the com.melodious.denon plugin (telnet). */
    val isDenonReceiver: Boolean get() = autoDetectedId.startsWith("melodious-denonavr-")

    /** A HEOS player the hub drives directly over the LAN via the com.melodious.denon plugin (HEOS CLI). */
    val isDenonHeos: Boolean get() = autoDetectedId.startsWith("melodious-heos-")

    /** Either Denon plugin device kind. */
    val isDenonDevice: Boolean get() = isDenonReceiver || isDenonHeos

    /** A Nintendo Switch 2 BLE wake device (Option C; Power Off is a documented no-op). */
    val isSwitch2Wake: Boolean get() = autoDetectedId.startsWith("melodious-switch2-")

    /** An Xbox the hub wakes and checks over the network (com.melodious.xbox); everything else is its IR device. */
    val isXboxConsole: Boolean get() = autoDetectedId.startsWith("melodious-xbox-")

    /** A Wake on LAN target (Power Off is a documented no-op). */
    val isWol: Boolean get() = autoDetectedId.startsWith("melodious-wol-")

    /** A saved Bluetooth keyboard target the hub publishes as an IP device (its keys go out over Bluetooth). */
    val isHubBluetooth: Boolean get() = autoDetectedId.startsWith("melodious-bt-")

    /** A Bluetooth LE device on the USB dongle (codex_ble on hci1, W7), driven over 127.0.0.1:8098. */
    val isBleDevice: Boolean get() = autoDetectedId.startsWith("melodious-ble-")

    /** The hub's melodious-ha- tag, or a Home Assistant manufacturer, as the web app decides it (isHaDevice). Not Transport: every IP device has 64. */
    val isHomeAssistant: Boolean
        get() = !isNetworkTv && !isWebOsTv && !isRokuTv && !isSamsungTv && !isFireTv && !isSonosSpeaker && !isSonyTv && !isEnigma2Receiver && !isDenonDevice && !isXboxConsole && !isSwitch2Wake && !isWol && !isHubBluetooth && !isBleDevice &&
            (autoDetectedId.startsWith("melodious-ha-") || manufacturer.contains("home assistant", ignoreCase = true))

    /**
     * Any other IP device (a stock Sony TV, a Roku): the IP bit in Device.Transport, or commands
     * the engine sends over the network (#324), as the web app's isNetwork decides it.
     */
    val isNetwork: Boolean
        get() = !isNetworkTv && !isWebOsTv && !isRokuTv && !isSamsungTv && !isFireTv && !isSonosSpeaker && !isSonyTv && !isEnigma2Receiver && !isDenonDevice && !isXboxConsole && !isSwitch2Wake && !isWol && !isHubBluetooth && !isBleDevice && !isHomeAssistant &&
            ((transport > 0 && transport and 64 != 0) || commands.any { it.isNetwork })
}

@Serializable
data class DeviceCommand(
    val name: String,
    val functionId: Int = 0,
    val keyCode: String = "",
    val isLearned: Boolean = false,
    val isRaw: Boolean = false,
    /** Command.TransportType, the Device.Transport bitmask; missing is IR (1). */
    val transportType: Int = 1,
) {
    /** Sent over the network, not as IR. */
    val isNetwork: Boolean get() = transportType > 0 && transportType and 64 != 0 && transportType and 1 == 0
}

/**
 * Resolved button action for a hard key or soft MenuItem in an Activity or Device view.
 */
@Serializable
data class ResolvedButtonAction(
    val buttonKey: String,
    val buttonLabel: String,
    val pressDeviceId: String,
    val pressDeviceName: String,
    val pressCommand: String,
    val pressFunctionId: Int = 0,
    val holdDeviceId: String? = null,
    val holdDeviceName: String? = null,
    val holdCommand: String? = null,
    val holdFunctionId: Int = 0,
    val doublePressDeviceId: String? = null,
    val doublePressDeviceName: String? = null,
    val doublePressCommand: String? = null,
    val doublePressFunctionId: Int = 0,
    /** #369: the press runs this sequence instead of sending one command. */
    val pressSequenceId: Int? = null,
    val pressSequenceName: String? = null,
    /** #369: the hold runs this sequence instead of sending one command. */
    val holdSequenceId: Int? = null,
    val holdSequenceName: String? = null,
) {
    val hasHold: Boolean
        get() = (!holdCommand.isNullOrBlank() && !holdDeviceId.isNullOrBlank()) || holdSequenceId != null
    val summaryText: String
        get() = when {
            pressSequenceId != null -> "Runs “${pressSequenceName ?: "sequence"}”"
            pressCommand.isNotBlank() -> "$pressDeviceName · $pressCommand"
            // #542: a key that only does something when held.
            holdSequenceId != null -> "No press · Hold: runs “${holdSequenceName ?: "a sequence"}”"
            hasHold -> "No press · Hold: $holdDeviceName · $holdCommand"
            else -> "No press"
        }
}

/**
 * An on-screen ("soft") button from an activity's touch-screen map (`16417Activity<id>`):
 * the labelled buttons Harmony remotes with screens show, such as Home or Sleep.
 */
data class SoftButton(
    val label: String,
    val deviceId: String,
    val deviceName: String,
    val command: String,
    val functionId: Int = 0,
    val order: Int = 0,
    /** Non-empty when the button runs a sequence; the command fields are then blank. */
    val steps: List<app.melodious.protocol.graph.SequenceStep> = emptyList(),
    /** FunctionGroupType from the map (2 = remote 123 number pad; 0 = ordinary on-screen row; null = untyped). */
    val functionGroupType: Int? = null,
    val holdDeviceId: String? = null,
    val holdCommand: String? = null,
    val holdFunctionId: Int = 0,
) {
    /** Single digit keys on the number pad (FunctionGroupType 2, or untyped bare digits), excluded from the soft-button list. */
    val digit: Int? get() = if (steps.isNotEmpty() || functionGroupType == 0) null else command.trim().takeIf { it.length == 1 }?.toIntOrNull()
}

/**
 * Wizard draft state for creating or editing an Activity.
 */
@Serializable
enum class ButtonMappingSource {
    @SerialName("default") DEFAULT,
    @SerialName("user") USER,
    @SerialName("existing") EXISTING,
}

@Serializable
data class WizardButtonMapping(
    val deviceId: String,
    val commandName: String,
    val functionId: Int = 0,
    val holdDeviceId: String? = null,
    val holdCommandName: String? = null,
    val holdFunctionId: Int = 0,
    val doublePressDeviceId: String? = null,
    val doublePressCommandName: String? = null,
    val doublePressFunctionId: Int = 0,
    /** #369: press runs this sequence (deviceId/commandName then blank). */
    val pressSequenceId: Int? = null,
    val pressSequenceName: String? = null,
    /** #369: hold runs this sequence instead of a hold command. */
    val holdSequenceId: Int? = null,
    val holdSequenceName: String? = null,
    val source: ButtonMappingSource = ButtonMappingSource.DEFAULT,
    val extra: Boolean = false,
)

@Serializable
data class WizardRoleDraft(
    val roleType: String,
    val deviceId: String,
    val input: String? = null,
    val powerDelay: Int? = null,
)

data class ActivityWizardDraft(
    val editActivityId: String? = null,
    val name: String = "",
    val type: Int = 1,
    val roles: List<WizardRoleDraft> = emptyList(),
    val buttons: Map<String, WizardButtonMapping> = emptyMap(),
    /** Device ids in power-on order; devices missing from the list follow in role order. */
    val powerOnOrder: List<String> = emptyList(),
    /** Device ids in power-off order; empty means "same as power-on". */
    val powerOffOrder: List<String> = emptyList(),
    /** Extra steps when the activity starts / ends. Null means "leave the hub's list untouched". */
    val enterSteps: List<app.melodious.protocol.graph.SequenceStep>? = emptyList(),
    val leaveSteps: List<app.melodious.protocol.graph.SequenceStep>? = emptyList(),
)

/**
 * Raw JSON resource container returned by `GET /api/activity-config` and mutated
 * in-place during transactional saves so unknown vendor keys survive byte-for-byte.
 */
data class HubConfigSnapshot(
    val revision: String,
    val rawRoot: JsonObject,
    val activityList: JsonObject,
    val mapList: JsonObject,
    val functionList: JsonObject,
    val deviceList: JsonObject,
    val activities: List<HubActivity>,
    val devices: List<HubDevice>,
    /** Live Home Assistant device state from the same response; null on hubs without `ha-state`. */
    val haState: HaStateEnvelope? = null,
)

@Serializable
data class SystemStatusSnapshot(
    val ok: Boolean = true,
    val firmware: String = "",
    val uptime: String = "",
    val memTotal: String = "",
    val memory: String = "",
    val uname: String = "",
    val mounts: String = "",
    val processes: String = "",
    val logs: String = "",
    val authMode: String = "open on local network",
    val cloudBlocked: Boolean = true,
    val timezone: String = "UTC",
) {
    val isAuthEnabled: Boolean
        get() = authMode.contains("sign-in required", ignoreCase = true)
}

@Serializable
data class IrCaptureAnalysis(
    val empty: Boolean,
    val mode: String,
    val keycode: String,
    val nec: String,
    val raw: String,
    val protocolId: Int = 2,
    val analysis: String = "",
)

@Serializable
data class BtAdapterStatus(
    val action: String = "",
    val connected: Boolean = false,
    val detectedAddress: String = "",
    val rawOutput: String = "",
    val error: String = "",
)

@Serializable
data class BtTextHelperStatus(
    val runtime: Boolean = false,
    val state: String = "unknown",
    val target: String = "",
    val sent: Int = 0,
    val skipped: Int = 0,
    val error: String = "",
    val live: Boolean = false,
    val remedy: String = "",
)

@Serializable
data class SavedBtDevice(
    val id: String,
    val name: String,
    val type: String = "btkeyboard",
    val bdaddr: String = "",
    val scripts: List<SavedBtScript> = emptyList(),
    /** Published on the hub as an IP device (POST /api/bt-harmony-device). */
    val harmony: Boolean = false,
    /** How long each key stays down, ms (hub default 5, range 5..500). */
    val pressMs: Int = 5,
)

@Serializable
data class SavedBtScript(
    val name: String,
    val delayMs: Int = 35,
    val script: String,
)
