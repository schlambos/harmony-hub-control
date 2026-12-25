package app.melodious

import android.app.Application
import android.content.Context
import android.net.wifi.WifiManager
import androidx.compose.ui.graphics.asImageBitmap
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import app.melodious.protocol.catalog.CatalogError
import app.melodious.protocol.catalog.CatalogService
import app.melodious.protocol.catalog.OkHttpCatalogHttp
import app.melodious.protocol.catalog.effectiveClientId
import app.melodious.protocol.catalog.normalizeClientId
import app.melodious.system.AuthTabSignIn
import app.melodious.system.HubPrefs
import app.melodious.system.LogitechTokenStore
import app.melodious.system.SavedHub
import app.melodious.system.RemoteNotification
import app.melodious.system.WidgetRenderer
import app.melodious.protocol.model.DeviceCommand
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import app.melodious.protocol.discovery.HubDiscovery
import app.melodious.protocol.graph.ActivityGraphBuilder
import app.melodious.protocol.hbus.HBusWebSocketClient
import app.melodious.protocol.ir.IrProtocolTools
import app.melodious.protocol.model.ActivityWizardDraft
import app.melodious.protocol.model.BluetoothSetup
import app.melodious.protocol.model.BtAdapterStatus
import app.melodious.protocol.model.BtTextHelperStatus
import app.melodious.protocol.model.ButtonMappingSource
import app.melodious.protocol.model.HaDeviceInfo
import app.melodious.protocol.model.HaState
import app.melodious.protocol.model.HaStateEnvelope
import app.melodious.protocol.model.HubActivity
import app.melodious.protocol.model.HubDevice
import app.melodious.protocol.model.HubConfigSnapshot
import app.melodious.protocol.model.HubEndpoint
import app.melodious.protocol.model.HomeControlDevice
import app.melodious.protocol.model.withSavedHubSettings
import app.melodious.protocol.model.isSameHubAs
import app.melodious.protocol.model.IrCaptureAnalysis
import app.melodious.protocol.model.RemoteLayout
import app.melodious.protocol.model.ResolvedButtonAction
import app.melodious.protocol.model.SoftButton
import app.melodious.protocol.model.DeviceSettings
import app.melodious.protocol.model.DeviceSettingsModel
import app.melodious.protocol.model.DeviceScreenRow
import app.melodious.protocol.model.DeviceTouchScreen
import app.melodious.protocol.model.DeviceTouchScreens
import app.melodious.protocol.hbus.SleepTimerState
import app.melodious.protocol.graph.SequenceStep
import app.melodious.protocol.graph.SoftButtonDraft
import app.melodious.protocol.graph.TouchScreenDraft
import app.melodious.protocol.graph.TouchScreenGraph
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonPrimitive
import app.melodious.protocol.model.OwnerBundleRestore
import app.melodious.protocol.model.Favorite
import app.melodious.protocol.model.Favorites
import app.melodious.protocol.model.SavedBtDevice
import app.melodious.protocol.model.SystemStatusSnapshot
import app.melodious.protocol.model.WizardButtonMapping
import app.melodious.protocol.model.WizardRoleDraft
import app.melodious.protocol.rest.CodexHubRestClient
import app.melodious.protocol.rest.HubApiException
import app.melodious.protocol.update.GitHubReleaseClient
import app.melodious.protocol.update.GitHubReleases
import app.melodious.protocol.rest.BleBond
import app.melodious.protocol.rest.BleScanDevice
import app.melodious.protocol.rest.HubBleEnable
import app.melodious.protocol.rest.HubNightMode
import app.melodious.protocol.rest.bleDeviceEntity
import app.melodious.protocol.rest.findHubLedAction
import app.melodious.protocol.update.HubSoftware
import app.melodious.protocol.update.LatestRelease
import app.melodious.protocol.update.ReleaseDownloader
import app.melodious.protocol.update.ReleaseFetch
import app.melodious.system.AppUpdater
import app.melodious.protocol.update.ReleaseVersion
import app.melodious.ssh.HubSshProvisioner
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.atomic.AtomicLong

enum class HubConnection { SEARCHING, CONNECTING, CONNECTED, UNREACHABLE, NOT_FOUND }

enum class RemoteMode { BUTTONS, TOUCHPAD, KEYBOARD }

/** What a remote surface is currently driving: a whole activity, or one device directly. */
sealed interface RemoteTarget {
    data class Activity(val id: String) : RemoteTarget
    data class Device(val id: String) : RemoteTarget
}

enum class SendStatus { PENDING, OK, FAILED }

data class SendLogEntry(
    val id: Long,
    val timestamp: String,
    val targetName: String,
    val commandName: String,
    val status: SendStatus,
    val error: String? = null,
)

data class UiMessage(val id: Long, val text: String, val isError: Boolean)

enum class AppUpdateStage { DOWNLOADING, CHECKING, INSTALLING }

/** The in-app update while it runs; [total] is -1 when GitHub didn't say. */
data class AppUpdateProgress(val stage: AppUpdateStage, val done: Long = 0, val total: Long = -1)

/** "A newer version is out" dialog: for this app, or for the hub when the app is current. */
data class UpdatePrompt(val title: String, val text: String, val url: String, val version: String, val forHub: Boolean)

/** State of the Import sheet's Logitech catalog tab, kept in the ViewModel. */
data class CatalogTabState(
    val deviceId: String = "",
    val matches: List<app.melodious.protocol.catalog.CatalogSearchMatch> = emptyList(),
    val preview: app.melodious.protocol.catalog.CatalogRowsResult? = null,
    val previewSummary: String = "",
    /** True when the hub's protocol list couldn't be read, so no KeyCode was checked. */
    val previewProtocolsUnreadable: Boolean = false,
    val status: String = "",
    val statusError: Boolean = false,
    val modelCheck: String = "",
    /** "brand\0model" the [modelCheck] text belongs to; stale results are dropped. */
    val modelCheckKey: String = "",
)

/** The question shown before anything is written to the user's Logitech account. */
data class CatalogAccountWriteRequest(val deviceName: String, val protocols: List<String>)

/** The question shown when the Logitech account has not accepted Harmony's terms. */
data class CatalogTouRequest(val touUrl: String)

/**
 * A hub switch the user asked for but hasn't confirmed yet. [hubId] is a
 * remembered hub id, or "" when [endpoint] isn't remembered yet.
 */
data class PendingHubSwitch(val hubId: String, val endpoint: HubEndpoint? = null)

/** A newly added hub (second onward) waiting for the user to name it. */
data class HubNamePrompt(val hubId: String, val suggestedName: String)

data class MelodiousUiState(
    val connection: HubConnection = HubConnection.SEARCHING,
    val connectionError: String? = null,
    val discoveredHubs: List<HubEndpoint> = emptyList(),
    val isScanningHubs: Boolean = false,
    val activeEndpoint: HubEndpoint? = null,
    val hbusConnected: Boolean = false,
    val savedHubs: List<SavedHub> = emptyList(),
    val activeHubId: String? = null,
    /** A hub switch waiting on the unsaved-changes question. */
    val pendingSwitch: PendingHubSwitch? = null,
    /** A newly added hub (second onward) waiting for a name. */
    val namePrompt: HubNamePrompt? = null,

    val configSnapshot: HubConfigSnapshot? = null,
    /** Live Home Assistant device state from the hub; null until the hub has sent any. */
    val haState: HaStateEnvelope? = null,
    /** What the hub believes each device is on (#307); null until asked, empty on an older hub. */
    val trackedInputs: Map<String, String?>? = null,
    val currentActivityId: String = "-1",
    /** Activity the user asked to start (or "-1" for power off) while the hub is still switching. */
    val pendingActivityId: String? = null,
    /** Hub statedigest activityStatus (0 off, 1 starting, 2 running, 3 turning off); null when unknown. */
    val activityStatus: Int? = null,
    /** Phone wall-clock time the hub's sleep timer will turn everything off; null when no timer. */
    val sleepTimerEndsAtMillis: Long? = null,

    val message: UiMessage? = null,
    val sendLog: List<SendLogEntry> = emptyList(),

    val remoteMode: RemoteMode = RemoteMode.BUTTONS,
    val volumeKeysEnabled: Boolean = true,
    val hapticsEnabled: Boolean = true,
    val notificationRemoteEnabled: Boolean = true,
    val notificationPermissionGranted: Boolean = true,
    val notificationPromptHandled: Boolean = false,

    // Activity editor
    val wizardOpen: Boolean = false,
    val wizardStep: Int = 0,
    val wizardDraft: ActivityWizardDraft = ActivityWizardDraft(),
    val wizardSaving: Boolean = false,

    // On-screen button editor: the draft is null while the editor is closed.
    val touchDraft: TouchScreenDraft? = null,
    val touchDraftDirty: Boolean = false,
    val touchSaving: Boolean = false,
    val deviceSettingsSaving: Boolean = false,
    val deviceScreenSaving: Boolean = false,
    /** Home-control devices the Logitech app added (#352); null until asked, empty on an older hub. */
    val homeControlDevices: List<HomeControlDevice>? = null,
    val homeControlRemoving: Boolean = false,

    // IR tools
    val irCapturing: Boolean = false,
    val lastIrCapture: IrCaptureAnalysis? = null,
    val irBusy: Boolean = false,
    val activeBatchRunId: String? = null,
    val batchSweepStatus: String? = null,

    // Logitech catalog account (tokens stay encrypted on the phone)
    val catalogSignedIn: Boolean = false,
    val catalogBusy: Boolean = false,
    val logitechClientId: String = "",
    /** In-tab catalog state: null while the Import sheet is closed. */
    val catalogTab: CatalogTabState? = null,
    /** A download waiting for the user's OK to briefly add the device to their Logitech account. */
    val catalogAccountWrite: CatalogAccountWriteRequest? = null,
    /** A sign-in waiting for the user to accept Logitech's Harmony terms. */
    val catalogTouAccept: CatalogTouRequest? = null,

    // Bluetooth & admin
    val btAdapterStatus: BtAdapterStatus = BtAdapterStatus(),
    val btTextHelperStatus: BtTextHelperStatus = BtTextHelperStatus(),
    val savedBtDevices: List<SavedBtDevice> = emptyList(),
    /** One Bluetooth setup action at a time (pair, scan, save, send). */
    val btBusy: Boolean = false,
    val btStatusMessage: String = "",
    val btStatusError: Boolean = false,
    /** Raw hub output for scan/adapter/status, like the web's readout. */
    val btRawOutput: String = "",
    val systemStatus: SystemStatusSnapshot = SystemStatusSnapshot(),
    val sshConsoleOutput: String = "",
    val sshBusy: Boolean = false,

    /** Settings › Back up and restore. */
    val restore: RestoreUiState = RestoreUiState(),
    /** The favorite channels editor; null while it is closed. */
    val favorites: FavoritesUiState? = null,

    // Update notices (nothing is downloaded or installed)
    val appVersion: String = "",
    /** Null until the user answers "Check for updates?". */
    val updateChecks: Boolean? = null,
    val updateReleaseCandidates: Boolean = false,
    val updateChecking: Boolean = false,
    val updateLastChecked: Long = 0L,
    /** Newer than this app, or null. */
    val latestApp: LatestRelease? = null,
    val latestHub: LatestRelease? = null,
    val hubSoftware: HubSoftware? = null,
    /** Night mode for the hub light: null until asked or when the hub can't say; see [HubNightMode]. */
    val hubNightMode: HubNightMode? = null,
    val nightModeSaving: Boolean = false,
    /** USB BLE dongle (W7): null until asked or when the hub can't say; see [HubBleEnable]. */
    val hubBle: HubBleEnable? = null,
    val bleSaving: Boolean = false,
    val bleScanResults: List<BleScanDevice> = emptyList(),
    val bleBonds: List<BleBond> = emptyList(),
    val bleBusy: Boolean = false,
    val updatePrompt: UpdatePrompt? = null,
    val appUpdateProgress: AppUpdateProgress? = null,
    /** Android needs "Install unknown apps" allowed for Melodious before the update can install. */
    val installPermissionNeeded: Boolean = false,
) {
    val hubUpdateNote: String get() = GitHubReleases.hubNote(hubSoftware, latestHub)

    val isConnected: Boolean get() = connection == HubConnection.CONNECTED && configSnapshot != null

    val activities: List<HubActivity>
        get() = configSnapshot?.activities.orEmpty().sortedBy { it.activityOrder }

    val devices: List<HubDevice>
        get() = configSnapshot?.devices.orEmpty()

    val runningActivity: HubActivity?
        get() = activities.firstOrNull { it.id == currentActivityId }

    val isEverythingOff: Boolean
        get() = RemoteLayout.isEverythingOff(currentActivityId)

    fun device(id: String?): HubDevice? = devices.firstOrNull { it.id == id }

    /** An HA device's own live state (null for other devices). */
    fun haInfo(device: HubDevice?): HaDeviceInfo? = HaState.describe(device, haState)

    /** What a device's state strip shows: its HA state, its LG port link, or both. */
    fun haStrip(device: HubDevice?): HaDeviceInfo? = HaState.stripFor(device, haState)

    fun activity(id: String?): HubActivity? = activities.firstOrNull { it.id == id }

    /** Distinct device names taking part in an activity, in role power-on order. */
    fun deviceNamesFor(activity: HubActivity): List<String> =
        activity.roles.sortedBy { it.powerOnOrder }
            .mapNotNull { role -> device(role.deviceId)?.name }
            .distinct()

    /** A device's power and timing settings as the hub stores them; null if the device is gone. */
    fun deviceSettings(deviceId: String): DeviceSettings? =
        configSnapshot?.let { DeviceSettingsModel.deviceEntry(it, deviceId) }?.let(DeviceSettingsModel::read)

    /** Where the device's remote screen comes from, and so what the app may do with it. */
    fun deviceTouchScreen(deviceId: String, pairedRemoteEquadIds: List<String> = emptyList()): DeviceTouchScreen =
        configSnapshot?.let { DeviceTouchScreens.state(it, deviceId, pairedRemoteEquadIds) } ?: DeviceTouchScreen.NO_TOUCH

    fun deviceScreenKeys(deviceId: String) =
        configSnapshot?.let { DeviceTouchScreens.keyRows(it, deviceId) }.orEmpty()

    /** The rows of a device's remote screen, in slot order, then the hidden ones (#310). */
    fun deviceScreenRows(deviceId: String): List<DeviceScreenRow> =
        configSnapshot?.let { DeviceTouchScreens.rows(it, deviceId) }.orEmpty()

    fun deviceCommandNames(deviceId: String): List<String> =
        configSnapshot?.let { DeviceSettingsModel.deviceEntry(it, deviceId) }?.let(DeviceSettingsModel::commandNames).orEmpty()

    /** On-screen buttons for an activity (number keys excluded; they feed the number pad). */
    fun softButtons(activityId: String): List<SoftButton> =
        configSnapshot?.let { ActivityGraphBuilder.resolveActivitySoftButtons(it, activityId) }.orEmpty()

    /** Every mapped key for a target, keyed by canonical firmware ButtonKey. */
    fun keyMap(target: RemoteTarget?): Map<String, ResolvedButtonAction> {
        val snapshot = configSnapshot ?: return emptyMap()
        return when (target) {
            null -> emptyMap()
            is RemoteTarget.Activity ->
                ActivityGraphBuilder.resolveActivityRemoteKeyMap(snapshot, target.id)
            is RemoteTarget.Device -> {
                val device = device(target.id) ?: return emptyMap()
                val overrides = DeviceTouchScreens.keyRows(snapshot, device.id)
                    .filter { it.overridden }.associate { it.key to it.command }
                val out = LinkedHashMap<String, ResolvedButtonAction>()
                for (hotspot in RemoteLayout.REMOTE_BUTTONS) {
                    if (hotspot.isPowerKey) continue
                    val key = hotspot.canonicalButtonKey ?: hotspot.label
                    val screenKey = if (key == "Dvr") "DVR" else key
                    val matched = if (screenKey in overrides) {
                        device.commands.firstOrNull { it.name == overrides[screenKey] }
                    } else {
                        RemoteLayout.matchCommand(device.commands, hotspot.aliases)
                    } ?: continue
                    out[key] = ResolvedButtonAction(
                        buttonKey = key,
                        buttonLabel = hotspot.label,
                        pressDeviceId = device.id,
                        pressDeviceName = device.name,
                        pressCommand = matched.name,
                        pressFunctionId = matched.functionId,
                    )
                }
                out
            }
        }
    }
}

/**
 * True when switching hubs must ask first: the on-screen button editor or the
 * activity wizard holds work that a switch would discard.
 */
internal fun shouldConfirmHubSwitch(state: MelodiousUiState): Boolean =
    state.touchDraftDirty || state.wizardOpen || state.favorites?.dirty == true

/**
 * Hub state with everything belonging to the previous hub dropped: config,
 * live state, editors and drafts, and hub snapshots. The caller sets
 * [MelodiousUiState.connection] and [MelodiousUiState.activeEndpoint] next.
 */
internal fun MelodiousUiState.clearedForHubSwitch(): MelodiousUiState = copy(
    configSnapshot = null,
    haState = null,
    currentActivityId = "-1",
    pendingActivityId = null,
    activityStatus = null,
    sleepTimerEndsAtMillis = null,
    connectionError = null,
    wizardOpen = false,
    wizardStep = 0,
    wizardDraft = ActivityWizardDraft(),
    wizardSaving = false,
    touchDraft = null,
    touchDraftDirty = false,
    touchSaving = false,
    deviceSettingsSaving = false,
    deviceScreenSaving = false,
    restore = RestoreUiState(),
    favorites = null,
    systemStatus = SystemStatusSnapshot(),
    btAdapterStatus = BtAdapterStatus(),
    btTextHelperStatus = BtTextHelperStatus(),
    savedBtDevices = emptyList(),
    hubSoftware = null,
    hubNightMode = null,
    nightModeSaving = false,
    hubBle = null,
    bleScanResults = emptyList(),
    bleBonds = emptyList(),
)

/** Largest catalog package the file picker reads (the Sony package is ~30 KB). */
private const val MAX_CATALOG_FILE_BYTES = 4 * 1024 * 1024

/** How long an image the hub didn't have is left alone before asking again. */
private const val IMAGE_MISS_MS = 60_000L

class MelodiousViewModel(application: Application) : AndroidViewModel(application) {
    private val prefs = HubPrefs(application)
    private val restClient = CodexHubRestClient()

    /* Activity icons the hub stores (docs/REMOTE_IMAGES.md), decoded once per
       name. A new icon always gets a new name, so a cached image never goes
       stale. */
    private val activityImages = object : LinkedHashMap<String, androidx.compose.ui.graphics.ImageBitmap>(16, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, androidx.compose.ui.graphics.ImageBitmap>?) = size > 48
    }

    /* When the hub last didn't have an image: lists recompose often, so a miss
       isn't asked for again for a minute. */
    private val missingActivityImages = HashMap<String, Long>()

    /** The activity's own icon from the hub, or null (none, not stored, or unreachable). */
    suspend fun activityImage(activity: HubActivity): androidx.compose.ui.graphics.ImageBitmap? {
        val name = activity.imageName ?: return null
        val endpoint = _uiState.value.activeEndpoint ?: return null
        val key = "${endpoint.host}:${endpoint.webUiPort}/$name"
        synchronized(activityImages) {
            activityImages[key]?.let { return it }
            val missedAt = missingActivityImages[key]
            if (missedAt != null && android.os.SystemClock.elapsedRealtime() - missedAt < IMAGE_MISS_MS) return null
        }
        val bitmap = runCatching { restClient.getRemoteImage(endpoint, name) }.getOrNull()?.let { bytes ->
            kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Default) {
                android.graphics.BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
            }?.asImageBitmap()
        }
        synchronized(activityImages) {
            if (bitmap == null) {
                missingActivityImages[key] = android.os.SystemClock.elapsedRealtime()
            } else {
                missingActivityImages.remove(key)
                activityImages[key] = bitmap
            }
        }
        return bitmap
    }

    private val discovery = HubDiscovery()
    private var hubRediscoveryJob: Job? = null
    private val hbusClient = HBusWebSocketClient(viewModelScope)
    private val sshProvisioner = HubSshProvisioner()
    /* Debug builds may point update checks at a test server (HubPrefs.updateTestBase); release
       builds only ever talk to GitHub. */
    private val updateTestBase: String = prefs.updateTestBase.takeIf {
        it.isNotBlank() && (application.applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0
    }.orEmpty()
    private val releaseClient = if (updateTestBase.isEmpty()) GitHubReleaseClient()
    else GitHubReleaseClient(releasesUrl = "$updateTestBase/releases")
    private val allowUpdateUrl: (String) -> Boolean =
        { url -> GitHubReleases.isGitHubUrl(url) || (updateTestBase.isNotEmpty() && url.startsWith("$updateTestBase/")) }
    private val releaseDownloader = ReleaseDownloader(isAllowed = allowUpdateUrl)
    private var appUpdateJob: Job? = null
    private val appVersion: String = runCatching {
        application.packageManager.getPackageInfo(application.packageName, 0).versionName
    }.getOrNull() ?: "0.0.0"
    private val catalogService = CatalogService(
        http = OkHttpCatalogHttp(),
        tokenStore = LogitechTokenStore(application),
        signInLauncher = AuthTabSignIn,
        clientIdProvider = { effectiveClientId(prefs.logitechClientId) },
        confirmAccountWrite = { deviceName, protocols -> askCatalogAccountWrite(deviceName, protocols) },
        confirmTouAccept = { touUrl -> askCatalogTouAccept(touUrl) },
    )
    private var catalogAccountWriteAnswer: CompletableDeferred<Boolean>? = null

    /** Show the account-write question and wait for [answerCatalogAccountWrite]. */
    private suspend fun askCatalogAccountWrite(deviceName: String, protocols: List<String>): Boolean {
        val answer = CompletableDeferred<Boolean>()
        catalogAccountWriteAnswer = answer
        _uiState.update { it.copy(catalogAccountWrite = CatalogAccountWriteRequest(deviceName, protocols)) }
        return try {
            answer.await()
        } finally {
            catalogAccountWriteAnswer = null
            _uiState.update { it.copy(catalogAccountWrite = null) }
        }
    }

    /** The user's answer to the account-write question; only the first answer counts. */
    fun answerCatalogAccountWrite(allow: Boolean) {
        catalogAccountWriteAnswer?.complete(allow)
    }

    private var catalogTouAnswer: CompletableDeferred<Boolean>? = null

    /** Show the Harmony terms question and wait for [answerCatalogTouAccept]. */
    private suspend fun askCatalogTouAccept(touUrl: String): Boolean {
        val answer = CompletableDeferred<Boolean>()
        catalogTouAnswer = answer
        _uiState.update { it.copy(catalogTouAccept = CatalogTouRequest(touUrl)) }
        return try {
            answer.await()
        } finally {
            catalogTouAnswer = null
            _uiState.update { it.copy(catalogTouAccept = null) }
        }
    }

    /** The user's answer to the Harmony terms question; only the first answer counts. */
    fun answerCatalogTouAccept(accept: Boolean) {
        catalogTouAnswer?.complete(accept)
    }

    private val _uiState = MutableStateFlow(
        MelodiousUiState(
            remoteMode = savedRemoteMode(prefs),
            volumeKeysEnabled = prefs.volumeKeysEnabled,
            hapticsEnabled = prefs.hapticsEnabled,
            notificationRemoteEnabled = prefs.notificationRemoteEnabled,
            notificationPermissionGranted = RemoteNotification.hasPermission(application),
            notificationPromptHandled = prefs.notificationPromptHandled,
            savedHubs = prefs.savedHubs(),
            activeHubId = prefs.activeHub()?.id,
            catalogSignedIn = catalogService.status().signedIn,
            logitechClientId = prefs.logitechClientId,
            appVersion = appVersion,
            updateChecks = prefs.updateChecks,
            updateReleaseCandidates = prefs.updateReleaseCandidates,
            updateLastChecked = prefs.updateLastChecked,
            latestApp = newerThanThisApp(prefs.updateLatestApp),
            latestHub = prefs.updateLatestHub,
        )
    )
    val uiState: StateFlow<MelodiousUiState> = _uiState.asStateFlow()

    /** The remote surface currently on screen; physical volume keys drive this first. */
    @Volatile
    var visibleRemoteTarget: RemoteTarget? = null

    private val ids = AtomicLong(1)
    private var statePollJob: Job? = null
    private var haStatePollJob: Job? = null
    private var lastStateVersion: String? = null
    private var repeatJob: Job? = null
    private var hbusHold: ResolvedButtonAction? = null
    private var inForeground = true
    private var hbusReconnectJob: Job? = null
    private var hbusBackoffMs = HBUS_MIN_BACKOFF_MS

    init {
        viewModelScope.launch {
            hbusClient.connectionState.collect { conn ->
                _uiState.update { it.copy(hbusConnected = conn is HBusWebSocketClient.ConnectionState.Connected) }
                when (conn) {
                    is HBusWebSocketClient.ConnectionState.Connected -> hbusBackoffMs = HBUS_MIN_BACKOFF_MS
                    is HBusWebSocketClient.ConnectionState.Error -> scheduleHbusReconnect()
                    else -> Unit
                }
            }
        }
        viewModelScope.launch {
            hbusClient.stateEvents.collect { digest -> applyHubState(digest.activityId, digest.activityStatus, digest.sleepTimer) }
        }
        // Keep the home-screen widget's cached activities and running state in step with the hub.
        viewModelScope.launch {
            _uiState
                .map { s -> Triple(s.isConnected, s.activities.map { it.id to it.name }, s.currentActivityId) }
                .distinctUntilChanged()
                .collect { (connected, activities, current) ->
                    if (!connected) return@collect
                    prefs.cachedActivities = activities
                    prefs.cachedCurrentActivityId = current
                    prefs.widgetPendingActivityId = null
                    WidgetRenderer.updateAll(getApplication())
                }
        }
        viewModelScope.launch {
            AppUpdater.events.collect { event ->
                _uiState.update { it.copy(appUpdateProgress = null) }
                when (event) {
                    AppUpdater.Event.Installed -> showMessage("Melodious is up to date.")
                    is AppUpdater.Event.Failed -> showMessage(event.message, isError = true)
                }
            }
        }
        start()
        checkForUpdatesIfDue()
    }

    // ========================================================================
    // Connection lifecycle
    // ========================================================================

    /** Fast path: reconnect to the saved hub; fall back to a LAN scan only if that fails. */
    private fun start() {
        val saved = prefs.savedEndpoint()
        if (saved != null) {
            viewModelScope.launch {
                if (!tryConnect(saved)) scanForHubs()
            }
        } else {
            scanForHubs()
        }
    }

    fun retryConnection() = start()

    fun scanForHubs() {
        viewModelScope.launch {
            _uiState.update {
                it.copy(
                    isScanningHubs = true,
                    connection = if (it.isConnected) it.connection else HubConnection.SEARCHING,
                )
            }
            val wifiManager = getApplication<Application>().applicationContext
                .getSystemService(Context.WIFI_SERVICE) as? WifiManager
            val multicastLock = wifiManager?.createMulticastLock("melodious_ssdp_lock")?.apply {
                setReferenceCounted(false)
                runCatching { acquire() }
            }
            val found = try {
                val hubs = prefs.savedHubs()
                discovery.discoverHubs(
                    extraHosts = hubs.map { it.host }.distinct(),
                    savedHubs = hubs.map { it.endpoint },
                )
                    // The Android emulator dev probes are not real hubs.
                    .filterNot { it.isSimulated && it.host == "10.0.2.2" }
            } catch (e: Exception) {
                emptyList()
            } finally {
                runCatching { if (multicastLock?.isHeld == true) multicastLock.release() }
            }
            _uiState.update { it.copy(discoveredHubs = found, isScanningHubs = false) }

            if (_uiState.value.isConnected) return@launch
            val saved = prefs.savedEndpoint()
            val preferred = found.firstOrNull { it.isSameHubAs(saved ?: return@firstOrNull false) }
                ?.withSavedHubSettings(saved)
                // First run only: with remembered hubs, a different hub never
                // becomes active by itself; the user taps it (asked when dirty).
                ?: found.singleOrNull()?.takeIf { saved == null }
            if (preferred != null) {
                // Never silently discard editor drafts: only auto-connect to the
                // same hub when unsaved work exists; anything else waits for a tap.
                val current = _uiState.value.activeEndpoint
                if (current != null && !preferred.isSameHubAs(current) && hasUnsavedHubEdits()) {
                    _uiState.update { it.copy(connection = HubConnection.UNREACHABLE) }
                } else {
                    tryConnect(preferred)
                }
            } else {
                _uiState.update { it.copy(connection = HubConnection.NOT_FOUND) }
            }
        }
    }

    fun connectManualHub(host: String, port: Int = 8080, username: String = "", password: String = "") {
        val cleanHost = host.trim()
        if (cleanHost.isEmpty()) return
        val remembered = HubEndpoint(name = "Hub", host = cleanHost, webUiPort = port, isSimulated = port == 8787)
            .withSavedHubSettings(prefs.savedHubs().map { it.endpoint })
        val typedAuth = username.takeIf { it.isNotBlank() }
            ?.let { CodexHubRestClient.buildBasicAuthHeader(it.trim(), password) }
        val endpoint = if (typedAuth != null) remembered.copy(basicAuthHeader = typedAuth) else remembered
        if (hasUnsavedHubEdits()) {
            _uiState.update { it.copy(pendingSwitch = PendingHubSwitch("", endpoint)) }
            return
        }
        viewModelScope.launch { tryConnect(endpoint) }
    }

    fun connectToHub(endpoint: HubEndpoint) {
        val scoped = endpoint.withSavedHubSettings(prefs.savedHubs().map { it.endpoint })
        val remembered = prefs.savedHubs().firstOrNull { it.endpoint.isSameHubAs(scoped) }
        if (remembered != null) {
            requestSwitchHub(remembered.id)
            return
        }
        if (hasUnsavedHubEdits()) {
            _uiState.update { it.copy(pendingSwitch = PendingHubSwitch("", scoped)) }
            return
        }
        viewModelScope.launch { tryConnect(scoped) }
    }

    /** A tap on a remembered hub: ask first when unsaved edits would be lost. */
    fun requestSwitchHub(id: String) {
        val hub = prefs.savedHubs().firstOrNull { it.id == id } ?: return
        if (hub.id == prefs.activeHub()?.id && _uiState.value.isConnected) return
        if (hasUnsavedHubEdits()) {
            _uiState.update { it.copy(pendingSwitch = PendingHubSwitch(hub.id)) }
            return
        }
        doSwitchHub(hub.id)
    }

    fun confirmSwitchHub() {
        val pending = _uiState.value.pendingSwitch ?: return
        _uiState.update { it.copy(pendingSwitch = null) }
        if (pending.hubId.isNotBlank()) doSwitchHub(pending.hubId)
        else pending.endpoint?.let { endpoint -> viewModelScope.launch { tryConnect(endpoint) } }
    }

    fun cancelSwitchHub() {
        _uiState.update { it.copy(pendingSwitch = null) }
    }

    private fun doSwitchHub(id: String) {
        val hub = prefs.setActiveHub(id) ?: return
        refreshSavedHubs()
        viewModelScope.launch { tryConnect(hub.endpoint) }
    }

    /** Rename a remembered hub; returns the error to show, or null on success. */
    fun renameHub(id: String, name: String): String? {
        val error = runCatching { prefs.renameHub(id, name) }.exceptionOrNull()?.message
        if (error == null) refreshSavedHubs()
        return error
    }

    fun removeHub(id: String) {
        val wasActive = prefs.activeHub()?.id == id
        prefs.removeHub(id)
        refreshSavedHubs()
        if (!wasActive) return
        val next = prefs.activeHub()
        if (next != null) {
            viewModelScope.launch { tryConnect(next.endpoint) }
        } else {
            teardownForHubSwitch()
            _uiState.update { it.copy(connection = HubConnection.NOT_FOUND, activeEndpoint = null) }
        }
    }

    /** The user's answer to the name prompt; returns the error to show, or null on success. */
    fun confirmHubName(name: String): String? {
        val prompt = _uiState.value.namePrompt ?: return null
        val error = runCatching { prefs.renameHub(prompt.hubId, name) }.exceptionOrNull()?.message
        if (error == null) {
            refreshSavedHubs()
            _uiState.update { it.copy(namePrompt = null) }
        }
        return error
    }

    fun dismissHubName() {
        _uiState.update { it.copy(namePrompt = null) }
    }

    private fun hasUnsavedHubEdits(): Boolean = shouldConfirmHubSwitch(_uiState.value)

    private fun refreshSavedHubs() {
        _uiState.update { it.copy(savedHubs = prefs.savedHubs(), activeHubId = prefs.activeHub()?.id) }
    }

    /** Stop everything talking to the old hub and drop its state; no draft carries over. */
    private fun teardownForHubSwitch() {
        statePollJob?.cancel()
        statePollJob = null
        haStatePollJob?.cancel()
        haStatePollJob = null
        hbusReconnectJob?.cancel()
        hbusClient.disconnect()
        lastStateVersion = null
        _uiState.update { it.clearedForHubSwitch() }
    }

    /**
     * #563: the saved address stopped answering (Wi-Fi off once Ethernet
     * works, a new DHCP lease). Rediscover the same hub by Hub ID, update
     * its remembered address in place, and reconnect — one line to the
     * user. No Hub ID, no match: the hub is simply offline and is never
     * replaced by another hub.
     */
    private fun rediscoverActiveHub(saved: HubEndpoint) {
        if (hubRediscoveryJob?.isActive == true) return
        if (saved.hubId.isBlank() || saved.isSimulated) return
        hubRediscoveryJob = viewModelScope.launch {
            val moved = runCatching {
                discovery.rediscoverMovedHub(saved, prefs.savedHubs().map { it.endpoint }) { candidate ->
                    hbusClient.fetchHubId(candidate)
                }
            }.getOrNull() ?: return@launch
            prefs.rememberHub(moved, activate = true)
            refreshSavedHubs()
            showMessage("Hub moved to ${moved.host}")
            tryConnect(moved, allowRediscovery = false)
        }
    }

    private suspend fun tryConnect(endpoint: HubEndpoint, allowRediscovery: Boolean = true): Boolean {
        val current = _uiState.value.activeEndpoint
        if (current != null && !endpoint.isSameHubAs(current)) teardownForHubSwitch()
        _uiState.update {
            it.copy(
                connection = HubConnection.CONNECTING,
                connectionError = null,
                activeEndpoint = endpoint,
            )
        }
        return try {
            val config = restClient.getActivityConfig(endpoint)
            val endpoint = if (endpoint.hubId.isNotBlank() || endpoint.isSimulated) endpoint
            else endpoint.copy(hubId = hbusClient.fetchHubId(endpoint).orEmpty())
            val currentActId = runCatching { restClient.getActivityState(endpoint) }.getOrDefault("-1")
            val wasKnown = prefs.savedHubs().any { it.endpoint.isSameHubAs(endpoint) }
            val saved = prefs.rememberHub(endpoint, activate = true)
            refreshSavedHubs()
            if (!wasKnown && prefs.savedHubs().size > 1) {
                _uiState.update { it.copy(namePrompt = HubNamePrompt(saved.id, saved.name)) }
            }
            _uiState.update {
                it.copy(
                    connection = HubConnection.CONNECTED,
                    activeEndpoint = endpoint,
                    configSnapshot = config,
                    haState = config.haState ?: it.haState,
                    currentActivityId = currentActId,
                    activityStatus = null,
                    pendingActivityId = null,
                )
            }
            hbusClient.connect(endpoint)
            startStatePolling(endpoint)
            refreshHubDetails()
            refreshHubSoftware(endpoint)
            refreshHubNightMode(endpoint)
            true
        } catch (e: Exception) {
            _uiState.update {
                it.copy(
                    connection = HubConnection.UNREACHABLE,
                    connectionError = friendlyError(e),
                )
            }
            if (allowRediscovery) rediscoverActiveHub(endpoint)
            false
        }
    }

    /** Pull system + Bluetooth status in the background; failures here never block control. */
    fun refreshHubDetails() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        viewModelScope.launch {
            val sys = runCatching { restClient.getSystemStatus(endpoint) }.getOrNull()
            val btText = runCatching { restClient.getBtTextStatus(endpoint) }.getOrNull()
            val btDevs = runCatching { restClient.getSavedBtDevices(endpoint) }.getOrNull()
            _uiState.update {
                // A switch that landed mid-flight must not be overwritten with the old hub's data.
                if (it.activeEndpoint?.isSameHubAs(endpoint) != true) it
                else it.copy(
                    systemStatus = sys ?: it.systemStatus,
                    btTextHelperStatus = btText ?: it.btTextHelperStatus,
                    savedBtDevices = btDevs ?: it.savedBtDevices,
                )
            }
        }
    }

    private suspend fun reloadConfig(endpoint: HubEndpoint) {
        val reloaded = restClient.getActivityConfig(endpoint)
        _uiState.update { it.copy(configSnapshot = reloaded, haState = reloaded.haState ?: it.haState) }
    }

    private fun startStatePolling(endpoint: HubEndpoint) {
        startHaStatePolling(endpoint)
        statePollJob?.cancel()
        lastStateVersion = null
        statePollJob = viewModelScope.launch {
            var consecutiveFailures = 0
            while (isActive) {
                // Poll faster while a start/stop is in flight so the busy screen clears promptly.
                delay(if (_uiState.value.pendingActivityId != null) 1500 else 4000)
                val polled = runCatching {
                    val poll = restClient.pollStateDigest(endpoint, lastStateVersion)
                    lastStateVersion = poll.version
                    if (poll.changed) {
                        val actId = poll.activityId ?: restClient.getActivityState(endpoint)
                        applyHubState(actId, poll.activityStatus, poll.sleepTimer)
                    }
                }
                if (polled.isSuccess) {
                    consecutiveFailures = 0
                } else if (++consecutiveFailures >= 3) {
                    // The hub may have moved address (#563); rediscovery
                    // reconnects by Hub ID, or leaves things as they are.
                    consecutiveFailures = 0
                    rediscoverActiveHub(endpoint)
                }
            }
        }
    }

    /**
     * Home Assistant pushes device state to the hub; read it every few seconds, like the web app,
     * while the hub has Home Assistant devices. Hubs without `/api/ha-state` just fail quietly.
     */
    private fun startHaStatePolling(endpoint: HubEndpoint) {
        haStatePollJob?.cancel()
        haStatePollJob = viewModelScope.launch {
            while (isActive) {
                delay(HA_STATE_POLL_MS)
                if (_uiState.value.devices.none { it.isHomeAssistant }) continue
                runCatching {
                    val current = _uiState.value.haState
                    val poll = restClient.getHaState(endpoint, current?.version)
                    val next = poll.envelope
                    if (poll.changed || current == null || current.version != next.version || current.stale != next.stale) {
                        _uiState.update { it.copy(haState = next) }
                    }
                }
            }
        }
    }

    /** Live updates dropped (hub reboot, Wi-Fi blip): retry with backoff while the app is in use. */
    private fun scheduleHbusReconnect() {
        if (hbusReconnectJob?.isActive == true) return
        hbusReconnectJob = viewModelScope.launch {
            delay(hbusBackoffMs)
            hbusBackoffMs = (hbusBackoffMs * 2).coerceAtMost(HBUS_MAX_BACKOFF_MS)
            val state = _uiState.value
            val endpoint = state.activeEndpoint
            if (inForeground && state.isConnected && endpoint != null && !state.hbusConnected) {
                hbusClient.connect(endpoint)
            }
        }
    }

    /** Stop background traffic while the app is not visible; resync instantly when it returns. */
    fun onAppBackground() {
        inForeground = false
        hbusReconnectJob?.cancel()
        stopHold()
        postNotificationRemote()
        statePollJob?.cancel()
        statePollJob = null
        haStatePollJob?.cancel()
        haStatePollJob = null
        hbusClient.disconnect()
    }

    fun onAppForeground() {
        RemoteNotification.cancel(getApplication())
        _uiState.update { it.copy(notificationPermissionGranted = RemoteNotification.hasPermission(getApplication())) }
        if (inForeground) return
        inForeground = true
        checkForUpdatesIfDue()
        // Back from Android's "Install unknown apps" page: carry on if the user allowed it.
        if (_uiState.value.installPermissionNeeded && AppUpdater.canInstall(getApplication())) installAppUpdate()
        val state = _uiState.value
        val endpoint = state.activeEndpoint
        if (endpoint == null || !state.isConnected) {
            start()
            return
        }
        viewModelScope.launch {
            runCatching { restClient.getActivityState(endpoint) }
                .onSuccess { actId -> applyHubState(actId, status = null) }
                .onFailure {
                    _uiState.update { s ->
                        s.copy(connection = HubConnection.UNREACHABLE, connectionError = friendlyError(it))
                    }
                    rediscoverActiveHub(endpoint)
                    return@launch
                }
            hbusClient.connect(endpoint)
            startStatePolling(endpoint)
        }
    }

    // ========================================================================
    // Preferences
    // ========================================================================

    /** Keyboard is a quick detour, never the default: only Buttons/Touchpad are remembered. */
    fun setRemoteMode(mode: RemoteMode) {
        if (mode != RemoteMode.KEYBOARD) prefs.remoteMode = mode.name
        _uiState.update { it.copy(remoteMode = mode) }
    }

    fun refreshKeyboardStatus() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        viewModelScope.launch {
            runCatching { restClient.getBtTextStatus(endpoint) }
                .onSuccess { status -> _uiState.update { it.copy(btTextHelperStatus = status) } }
        }
    }

    /**
     * Single entry point for "what is the hub doing". A pending start/stop is only cleared once the
     * hub confirms it finished; the hub answers the run request before it has actually switched, and
     * its intermediate digests still report the old activity.
     */
    private fun applyHubState(activityId: String, status: Int?, sleepTimer: SleepTimerState? = null) {
        _uiState.update { s ->
            val pending = s.pendingActivityId
            val finished = status == null || status == STATUS_RUNNING || status == STATUS_OFF
            val confirmed = pending != null && activityId == pending && finished
            val switchedActivity = activityId != s.currentActivityId && activityId != "-1"
            s.copy(
                currentActivityId = activityId,
                activityStatus = status,
                pendingActivityId = if (confirmed) null else pending,
                remoteMode = if (switchedActivity && s.remoteMode == RemoteMode.KEYBOARD) savedRemoteMode(prefs) else s.remoteMode,
                sleepTimerEndsAtMillis = when {
                    activityId == "-1" -> null
                    sleepTimer == null -> s.sleepTimerEndsAtMillis
                    sleepTimer.isRunning -> System.currentTimeMillis() + sleepTimer.secondsRemaining * 1000
                    else -> null
                },
            )
        }
    }

    fun setVolumeKeysEnabled(enabled: Boolean) {
        prefs.volumeKeysEnabled = enabled
        _uiState.update { it.copy(volumeKeysEnabled = enabled) }
    }

    fun setHapticsEnabled(enabled: Boolean) {
        prefs.hapticsEnabled = enabled
        _uiState.update { it.copy(hapticsEnabled = enabled) }
    }

    // ========================================================================
    // Logitech catalog account
    // ========================================================================

    fun catalogSignIn() {
        if (_uiState.value.catalogBusy) return
        _uiState.update { it.copy(catalogBusy = true) }
        viewModelScope.launch {
            runCatching { catalogService.signIn() }
                .onSuccess { status ->
                    _uiState.update { it.copy(catalogBusy = false, catalogSignedIn = status.signedIn) }
                    if (status.signedIn) showMessage("Signed in to Logitech.")
                }
                .onFailure { err ->
                    _uiState.update {
                        it.copy(catalogBusy = false, catalogSignedIn = catalogService.status().signedIn)
                    }
                    showMessage(err.message ?: "Sign-in failed.", isError = true)
                }
        }
    }

    fun catalogSignOut() {
        if (_uiState.value.catalogBusy) return
        _uiState.update { it.copy(catalogBusy = true) }
        viewModelScope.launch {
            runCatching { catalogService.signOut() }
                .onSuccess {
                    _uiState.update { it.copy(catalogBusy = false, catalogSignedIn = false) }
                    showMessage("Signed out of Logitech.")
                }
                .onFailure { err ->
                    _uiState.update { it.copy(catalogBusy = false) }
                    showMessage(err.message ?: "Sign-out failed.", isError = true)
                }
        }
    }

    // ========================================================================
    // Logitech catalog tab (Import sheet)
    // ========================================================================

    private var modelCheckInFlight = false

    fun openCatalogTab(deviceId: String) {
        if (_uiState.value.catalogTab?.deviceId == deviceId) return
        _uiState.update { it.copy(catalogTab = CatalogTabState(deviceId = deviceId)) }
    }

    fun closeCatalogTab() {
        _uiState.update { it.copy(catalogTab = null) }
    }

    /**
     * The debounced model check: at most one request in flight, and a result
     * is dropped when the fields have changed since it was sent. The tab
     * composable debounces (600 ms) and never calls this for pre-filled or
     * blank values. Anonymous: it never signs in.
     */
    fun checkCatalogModel(manufacturer: String, model: String) {
        if (modelCheckInFlight) return
        modelCheckInFlight = true
        val m = manufacturer.trim()
        val n = model.trim()
        viewModelScope.launch {
            try {
                val res = catalogService.checkModel(m, n)
                val tab = _uiState.value.catalogTab ?: return@launch
                // Only publish when the tab is still open; the composable
                // re-checks the displayed fields before showing it.
                _uiState.update {
                    it.copy(
                        catalogTab = tab.copy(
                            modelCheck = if (res.found) "Logitech knows this as ${res.model.ifBlank { n }}"
                            else "Not found under that name",
                            modelCheckKey = "$m\u0000$n",
                        )
                    )
                }
            } catch (_: Exception) {
                _uiState.update { s ->
                    s.catalogTab?.let { t -> s.copy(catalogTab = t.copy(modelCheck = "", modelCheckKey = "")) } ?: s
                }
            } finally {
                modelCheckInFlight = false
            }
        }
    }

    fun catalogSearch(brand: String, model: String) {
        val m = brand.trim()
        val n = model.trim()
        if (m.isEmpty() || n.isEmpty()) {
            updateCatalogTab { it.copy(status = "Enter both the brand and the model (part of the model is enough).", statusError = true) }
            return
        }
        if (_uiState.value.catalogBusy) return
        _uiState.update { s ->
            s.copy(
                catalogBusy = true,
                catalogTab = (s.catalogTab ?: CatalogTabState()).copy(matches = emptyList(), preview = null, previewSummary = "", status = "Searching Logitech's catalog…", statusError = false),
            )
        }
        viewModelScope.launch {
            runCatching { catalogService.search(m, n) }
                .onSuccess { matches ->
                    _uiState.update { s ->
                        s.copy(
                            catalogBusy = false,
                            catalogSignedIn = true,
                            catalogTab = (s.catalogTab ?: CatalogTabState()).copy(
                                matches = matches,
                                status = "Found ${matches.size} catalog match${if (matches.size == 1) "" else "es"}. Pick one to download its commands.",
                                statusError = false,
                            ),
                        )
                    }
                }
                .onFailure { err -> catalogTabError(err, "Catalog search failed.") }
        }
    }

    fun catalogDownload(match: app.melodious.protocol.catalog.CatalogSearchMatch) {
        if (_uiState.value.catalogBusy) return
        _uiState.update { s ->
            s.copy(
                catalogBusy = true,
                catalogTab = (s.catalogTab ?: CatalogTabState()).copy(
                    preview = null, previewSummary = "",
                    status = "Downloading ${match.displayText} from Logitech…", statusError = false,
                ),
            )
        }
        viewModelScope.launch {
            runCatching { catalogService.download(match.id, match.manufacturer, match.model) }
                .onSuccess { pkg ->
                    _uiState.update { it.copy(catalogSignedIn = true) }
                    previewCatalogPackage(pkg, "Logitech catalog")
                }
                .onFailure { err -> catalogTabError(err, "Catalog download failed.") }
        }
    }

    /** The picker could not read the chosen file (or it was over 4 MB). */
    fun openCatalogFileUnreadable(name: String) {
        updateCatalogTab { it.copy(status = "$name is not a catalog package (not JSON)", statusError = true) }
    }

    /** Parse and preview a harmony-catalog-*.json file's contents (at most 4 MB). */
    fun openCatalogFile(name: String, text: String) {
        if (text.toByteArray(Charsets.UTF_8).size > MAX_CATALOG_FILE_BYTES) {
            updateCatalogTab { it.copy(status = "$name is not a catalog package (not JSON)", statusError = true) }
            return
        }
        val pkg = runCatching { kotlinx.serialization.json.Json.parseToJsonElement(text) }.getOrNull()
        if (pkg == null) {
            updateCatalogTab { it.copy(status = "$name is not a catalog package (not JSON)", statusError = true) }
            return
        }
        if (!app.melodious.protocol.catalog.isCatalogPackage(pkg)) {
            updateCatalogTab {
                it.copy(status = "$name is not a Logitech catalog package from tools/catalog/harmony_catalog.py.", statusError = true)
            }
            return
        }
        previewCatalogPackage(pkg, name)
    }

    private fun previewCatalogPackage(pkg: kotlinx.serialization.json.JsonElement, label: String) {
        val endpoint = _uiState.value.activeEndpoint
        viewModelScope.launch {
            if (endpoint == null) {
                finishCatalogPreview(emptyList(), pkg, label, protocolsUnreadable = true)
                return@launch
            }
            // What this hub's import adds by itself: an app newer than its hub must not
            // count protocols the hub would refuse (#289).
            val support = restClient.getHubCatalogSupport(endpoint)
            runCatching { restClient.getSupportedHubProtocolNames(endpoint, support.builtin) }
                .onSuccess { names -> finishCatalogPreview(names, pkg, label, protocolsUnreadable = false, bundled = support.bundled) }
                .onFailure { finishCatalogPreview(emptyList(), pkg, label, protocolsUnreadable = true, bundled = support.bundled) }
        }
    }

    private fun finishCatalogPreview(
        protocols: List<String>,
        pkg: kotlinx.serialization.json.JsonElement,
        label: String,
        protocolsUnreadable: Boolean,
        bundled: Boolean = false,
    ) {
        val converted = app.melodious.protocol.catalog.catalogRows(pkg, protocols, bundled)
        val summary = app.melodious.protocol.catalog.describeCatalogRows(converted)
        _uiState.update { s ->
            s.copy(
                catalogBusy = false,
                catalogTab = (s.catalogTab ?: CatalogTabState()).copy(
                    preview = converted,
                    previewSummary = summary,
                    previewProtocolsUnreadable = protocolsUnreadable,
                    status = if (protocolsUnreadable) {
                        "Loaded $label, but the hub's protocol list couldn't be read, so no KeyCode can be checked yet."
                    } else {
                        "Loaded $label: $summary."
                    },
                    statusError = false,
                ),
            )
        }
    }

    /** Imports the preview rows to the tab's device; returns through the snackbar on success. */
    fun catalogImport(device: HubDevice, onDone: () -> Unit) {
        val tab = _uiState.value.catalogTab ?: return
        val rows = tab.preview?.rows.orEmpty()
        if (rows.isEmpty()) {
            updateCatalogTab { it.copy(status = "Nothing to import yet: open a catalog package with importable commands first.", statusError = true) }
            return
        }
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (_uiState.value.catalogBusy) return
        _uiState.update { s ->
            s.copy(catalogBusy = true, catalogTab = (s.catalogTab ?: CatalogTabState()).copy(status = "Importing… the hub backs up its device list first.", statusError = false))
        }
        viewModelScope.launch {
            runCatching {
                val protocols = tab.preview?.protocolsToAdd.orEmpty()
                val reply = restClient.importCatalogCommands(endpoint, device.id, rows, protocols)
                runCatching { reloadConfig(endpoint) }
                reply
            }.onSuccess { reply ->
                _uiState.update { it.copy(catalogBusy = false) }
                onDone()
                val msg = reply["message"]?.jsonPrimitive?.content.orEmpty()
                showMessage("Imported to ${device.name}. $msg".trim())
            }.onFailure { err ->
                _uiState.update { it.copy(catalogBusy = false) }
                val msg = if (err is app.melodious.protocol.rest.HubApiException && err.statusCode == 404) {
                    "Your hub's Melodious software is older than this app; update the hub"
                } else {
                    err.message ?: "Import failed."
                }
                updateCatalogTab { it.copy(status = msg, statusError = true) }
            }
        }
    }

    private fun catalogTabError(err: Throwable, fallback: String) {
        _uiState.update { s ->
            s.copy(
                catalogBusy = false,
                catalogSignedIn = if (err.message?.contains("sign in", ignoreCase = true) == true) false else s.catalogSignedIn,
                catalogTab = (s.catalogTab ?: CatalogTabState()).copy(status = err.message ?: fallback, statusError = true),
            )
        }
    }

    private inline fun updateCatalogTab(crossinline f: (CatalogTabState) -> CatalogTabState) {
        _uiState.update { s -> s.catalogTab?.let { s.copy(catalogTab = f(it)) } ?: s }
    }

    /** Returns false (and shows why) when the client_id is not usable. */
    fun saveLogitechClientId(value: String): Boolean {
        val clean = try {
            normalizeClientId(value)
        } catch (e: CatalogError) {
            showMessage(e.message ?: "Invalid client_id", isError = true)
            return false
        }
        prefs.logitechClientId = clean
        _uiState.update { it.copy(logitechClientId = clean) }
        showMessage(
            if (clean.isEmpty()) "Reset to built-in OAuth client_id."
            else "Saved custom OAuth client_id."
        )
        return true
    }

    fun setNotificationRemoteEnabled(enabled: Boolean) {
        prefs.notificationRemoteEnabled = enabled
        _uiState.update { it.copy(notificationRemoteEnabled = enabled) }
    }

    fun dismissNotificationPrompt() {
        prefs.notificationPromptHandled = true
        _uiState.update { it.copy(notificationPromptHandled = true) }
    }

    fun onNotificationPermissionResult(granted: Boolean) {
        prefs.notificationPromptHandled = true
        if (granted) prefs.notificationRemoteEnabled = true
        _uiState.update {
            it.copy(
                notificationPromptHandled = true,
                notificationPermissionGranted = granted,
                notificationRemoteEnabled = if (granted) true else it.notificationRemoteEnabled,
            )
        }
        if (granted) showMessage("Lock-screen controls will appear when you leave the app")
    }

    /** Lock-screen / shade controls for whatever is running, shown only while the app is not in front. */
    private fun postNotificationRemote() {
        val state = _uiState.value
        val activity = state.runningActivity ?: return
        if (!state.isConnected) return
        RemoteNotification.post(
            context = getApplication(),
            activity = activity,
            subtitle = state.deviceNamesFor(activity).joinToString(" · "),
            keys = state.keyMap(RemoteTarget.Activity(activity.id)),
        )
    }

    // ========================================================================
    // Update notices: GitHub's release list, once a day after the user says yes
    // ========================================================================

    private fun newerThanThisApp(release: LatestRelease?): LatestRelease? {
        val latest = ReleaseVersion.parse(release?.version) ?: return null
        val mine = ReleaseVersion.parse(appVersion) ?: return null
        return release.takeIf { latest > mine }
    }

    fun setUpdateChecks(enabled: Boolean) {
        prefs.updateChecks = enabled
        _uiState.update { it.copy(updateChecks = enabled) }
        if (enabled) checkForUpdatesIfDue()
    }

    fun setUpdateReleaseCandidates(enabled: Boolean) {
        prefs.updateReleaseCandidates = enabled
        _uiState.update {
            it.copy(
                updateReleaseCandidates = enabled,
                latestApp = newerThanThisApp(prefs.updateLatestApp),
                latestHub = prefs.updateLatestHub,
                updatePrompt = null,
            )
        }
    }

    private fun checkForUpdatesIfDue() {
        if (prefs.updateChecks != true) return
        if (System.currentTimeMillis() - prefs.updateLastChecked < GitHubReleases.CHECK_INTERVAL_MS) return
        checkForUpdates(manual = false)
    }

    /** Scheduled checks speak only about versions not yet dismissed; a manual check always answers. */
    fun checkForUpdates(manual: Boolean = true) {
        if (_uiState.value.updateChecking) return
        _uiState.update { it.copy(updateChecking = true) }
        viewModelScope.launch {
            val etag = prefs.updateEtag.takeIf { prefs.updateLastChecked > 0 }
            val result = releaseClient.fetch(etag, "Melodious/$appVersion (Android)")
            when (result) {
                is ReleaseFetch.Fresh -> prefs.saveUpdatePicks(
                    etag = result.etag,
                    checkedAt = System.currentTimeMillis(),
                    stableApp = GitHubReleases.latestAndroid(result.releases, allowUpdateUrl),
                    stableHub = GitHubReleases.latestHub(result.releases, allowUpdateUrl),
                    candidateApp = GitHubReleases.latestAndroid(result.releases, allowUpdateUrl, releaseCandidates = true),
                    candidateHub = GitHubReleases.latestHub(result.releases, allowUpdateUrl, releaseCandidates = true),
                )
                ReleaseFetch.NotModified -> prefs.updateLastChecked = System.currentTimeMillis()
                is ReleaseFetch.RateLimited ->
                    if (manual) showMessage("GitHub is limiting requests from this network. Try again later.", isError = true)
                is ReleaseFetch.Failed -> if (manual) showMessage(result.message, isError = true)
            }
            _uiState.value.activeEndpoint?.let { refreshHubSoftware(it).join() }
            val latestApp = newerThanThisApp(prefs.updateLatestApp)
            val latestHub = prefs.updateLatestHub
            _uiState.update {
                it.copy(
                    updateChecking = false,
                    updateLastChecked = prefs.updateLastChecked,
                    latestApp = latestApp,
                    latestHub = latestHub,
                )
            }
            val state = _uiState.value
            val prompt = when {
                latestApp != null && (manual || latestApp.version != prefs.updateDismissed) -> UpdatePrompt(
                    title = "Melodious ${latestApp.versionLabel} is available",
                    text = "You have $appVersion. Install downloads it from GitHub, checks it, and updates this app; your settings stay." +
                        state.hubUpdateNote.takeIf { it.isNotEmpty() }?.let { "\n\n$it" }.orEmpty(),
                    url = latestApp.url,
                    version = latestApp.version,
                    forHub = false,
                )
                latestHub != null && state.hubUpdateNote.isNotEmpty() &&
                    (manual || latestHub.version != prefs.updateDismissedHub) -> UpdatePrompt(
                    title = "Hub software ${latestHub.versionLabel} is available",
                    text = state.hubUpdateNote,
                    url = latestHub.url,
                    version = latestHub.version,
                    forHub = true,
                )
                else -> null
            }
            _uiState.update { it.copy(updatePrompt = prompt) }
            if (manual && prompt == null && (result is ReleaseFetch.Fresh || result == ReleaseFetch.NotModified)) {
                showMessage("Melodious is up to date.")
            }
        }
    }

    /** "Later" (or opening the release page): scheduled checks stop mentioning this version. */
    fun dismissUpdatePrompt() {
        val prompt = _uiState.value.updatePrompt ?: return
        if (prompt.forHub) prefs.updateDismissedHub = prompt.version else prefs.updateDismissed = prompt.version
        _uiState.update { it.copy(updatePrompt = null) }
    }

    /**
     * Download the newer APK from the GitHub release, check it against the release's SHA256SUMS and
     * this app's signing key, then let Android install it over this app.
     */
    fun installAppUpdate() {
        val release = _uiState.value.latestApp ?: return
        if (appUpdateJob?.isActive == true) return
        val app = getApplication<Application>()
        if (!AppUpdater.canInstall(app)) {
            _uiState.update { it.copy(updatePrompt = null, installPermissionNeeded = true) }
            return
        }
        _uiState.update {
            it.copy(updatePrompt = null, installPermissionNeeded = false, appUpdateProgress = AppUpdateProgress(AppUpdateStage.DOWNLOADING))
        }
        appUpdateJob = viewModelScope.launch {
            try {
                val dir = java.io.File(app.cacheDir, "updates").apply { deleteRecursively() }
                var lastPercent = -1L
                val apk = releaseDownloader.fetchVerified(release, "melodious-${release.version}.apk", dir) { done, total ->
                    val percent = if (total > 0) done * 100 / total else -1
                    if (percent != lastPercent) {
                        lastPercent = percent
                        _uiState.update { it.copy(appUpdateProgress = AppUpdateProgress(AppUpdateStage.DOWNLOADING, done, total)) }
                    }
                }
                _uiState.update { it.copy(appUpdateProgress = AppUpdateProgress(AppUpdateStage.CHECKING)) }
                AppUpdater.check(app, apk)?.let { reason -> throw IllegalStateException(reason) }
                _uiState.update { it.copy(appUpdateProgress = AppUpdateProgress(AppUpdateStage.INSTALLING)) }
                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) { AppUpdater.install(app, apk) }
            } catch (e: kotlinx.coroutines.CancellationException) {
                _uiState.update { it.copy(appUpdateProgress = null) }
                throw e
            } catch (e: Exception) {
                _uiState.update { it.copy(appUpdateProgress = null) }
                showMessage(e.message ?: "The update didn't install.", isError = true)
            }
        }
    }

    fun cancelAppUpdate() {
        if (_uiState.value.appUpdateProgress?.stage != AppUpdateStage.DOWNLOADING) return
        appUpdateJob?.cancel()
        _uiState.update { it.copy(appUpdateProgress = null) }
    }

    fun dismissInstallPermission() {
        _uiState.update { it.copy(installPermissionNeeded = false) }
    }

    private fun refreshHubNightMode(endpoint: HubEndpoint) = viewModelScope.launch {
        val nightMode = restClient.getHubNightMode(endpoint) ?: return@launch
        _uiState.update {
            if (it.activeEndpoint?.isSameHubAs(endpoint) != true) it
            else it.copy(hubNightMode = nightMode)
        }
    }

    /** The "Night mode for the hub light" switch. The switch follows what the hub answers. */
    fun setNightMode(enabled: Boolean) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (_uiState.value.hubNightMode == null || _uiState.value.nightModeSaving) return
        viewModelScope.launch {
            _uiState.update { it.copy(nightModeSaving = true) }
            runCatching { restClient.setHubNightMode(endpoint, enabled) }
                .onSuccess { answer ->
                    _uiState.update {
                        if (it.activeEndpoint?.isSameHubAs(endpoint) != true) it else it.copy(hubNightMode = answer)
                    }
                    showMessage(
                        if (answer.enabled) "Night mode is on. The light shows errors and pairing only."
                        else "Night mode is off"
                    )
                }
                .onFailure { showMessage("Couldn't change night mode — ${friendlyError(it)}", isError = true) }
            _uiState.update { it.copy(nightModeSaving = false) }
        }
    }

    private fun refreshHubBle(endpoint: HubEndpoint) = viewModelScope.launch {
        val ble = restClient.getHubBleEnable(endpoint) ?: return@launch
        _uiState.update {
            if (it.activeEndpoint?.isSameHubAs(endpoint) != true) it
            else it.copy(hubBle = ble)
        }
        if (ble.enabled) refreshBleBonds(endpoint)
    }

    private fun refreshBleBonds(endpoint: HubEndpoint) = viewModelScope.launch {
        runCatching { restClient.getBleBonds(endpoint) }
            .onSuccess { bonds ->
                _uiState.update {
                    if (it.activeEndpoint?.isSameHubAs(endpoint) != true) it else it.copy(bleBonds = bonds)
                }
            }
    }

    /** The USB BLE dongle switch in Settings > Bluetooth. Follows the hub's answer. */
    fun setBleEnabled(enabled: Boolean) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (_uiState.value.hubBle == null || _uiState.value.bleSaving) return
        viewModelScope.launch {
            _uiState.update { it.copy(bleSaving = true) }
            runCatching { restClient.setHubBleEnabled(endpoint, enabled) }
                .onSuccess { answer ->
                    _uiState.update {
                        if (it.activeEndpoint?.isSameHubAs(endpoint) != true) it else it.copy(hubBle = answer)
                    }
                    showMessage(
                        if (answer.enabled) "USB Bluetooth LE is on. Restart the hub with the dongle in its powered OTG hub."
                        else "USB Bluetooth LE is off. It takes effect at the next restart."
                    )
                }
                .onFailure { showMessage("Couldn't change Bluetooth LE — ${friendlyError(it)}", isError = true) }
            _uiState.update { it.copy(bleSaving = false) }
        }
    }

    fun refreshBlePanel() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        refreshHubBle(endpoint)
    }

    fun scanBleDevices() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (_uiState.value.bleBusy) return
        viewModelScope.launch {
            _uiState.update { it.copy(bleBusy = true) }
            runCatching { restClient.scanBleDevices(endpoint) }
                .onSuccess { devices ->
                    _uiState.update { it.copy(bleScanResults = devices) }
                    if (devices.isEmpty()) showMessage("No BLE devices found. Make sure the target is advertising.")
                }
                .onFailure { showMessage("BLE scan failed — ${friendlyError(it)}", isError = true) }
            _uiState.update { it.copy(bleBusy = false) }
        }
    }

    fun pairBleDevice(device: BleScanDevice) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (_uiState.value.bleBusy) return
        viewModelScope.launch {
            _uiState.update { it.copy(bleBusy = true) }
            runCatching { restClient.pairBleDevice(endpoint, device.address, device.addrType) }
                .onSuccess {
                    showMessage("Paired ${device.name.ifBlank { device.address }}")
                    refreshBleBonds(endpoint)
                }
                .onFailure { showMessage("Pairing failed — ${friendlyError(it)}", isError = true) }
            _uiState.update { it.copy(bleBusy = false) }
        }
    }

    /** Starts or stops advertising as a BLE HID keyboard/remote on hci1. */
    fun setBleHogp(start: Boolean) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (_uiState.value.bleBusy) return
        viewModelScope.launch {
            _uiState.update { it.copy(bleBusy = true) }
            runCatching { restClient.setBleHogp(endpoint, start) }
                .onSuccess {
                    showMessage(
                        if (start) "The hub is advertising as a BLE keyboard. Pair it from the TV or computer."
                        else "BLE keyboard advertising stopped."
                    )
                }
                .onFailure { showMessage("BLE keyboard failed — ${friendlyError(it)}", isError = true) }
            _uiState.update { it.copy(bleBusy = false) }
        }
    }

    /** Adds a bonded BLE peer as a Harmony device (Devices -> Bluetooth LE device). */
    fun addBleDeviceAsHarmony(bond: BleBond) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        val entity = bleDeviceEntity(bond.address) ?: run {
            showMessage("That address cannot become a Harmony device.", isError = true)
            return
        }
        // CommitBleDevices replaces the whole BLE set: keep the existing
        // BLE devices (their {d} token is the entity) and add this one.
        val existing = _uiState.value.devices
            .filter { it.isBleDevice }
            .mapNotNull { dev -> dev.haKey?.let { mapOf("entity" to it, "name" to dev.name) } }
        if (existing.any { it["entity"] == entity }) {
            showMessage("That BLE device is already a Harmony device.")
            return
        }
        viewModelScope.launch {
            runCatching {
                restClient.saveBleDevices(endpoint, existing + mapOf("entity" to entity, "name" to bond.address))
            }
                .onSuccess { showMessage("Added ${bond.address} as a Bluetooth LE device.") }
                .onFailure { showMessage("Couldn't add the BLE device — ${friendlyError(it)}", isError = true) }
        }
    }

    private fun refreshHubSoftware(endpoint: HubEndpoint) = viewModelScope.launch {
        val software = restClient.getHubSoftware(endpoint) ?: return@launch
        _uiState.update {
            if (it.activeEndpoint?.isSameHubAs(endpoint) != true) it
            else it.copy(hubSoftware = software)
        }
    }

    fun consumeMessage(id: Long) {
        _uiState.update { if (it.message?.id == id) it.copy(message = null) else it }
    }

    fun showHint(text: String) = showMessage(text)

    private fun showMessage(text: String, isError: Boolean = false) {
        _uiState.update { it.copy(message = UiMessage(ids.incrementAndGet(), text, isError)) }
    }

    // ========================================================================
    // Remote keys
    // ========================================================================

    fun pressKey(target: RemoteTarget, buttonKey: String, longPress: Boolean = false) {
        val resolved = _uiState.value.keyMap(target)[buttonKey] ?: return
        val activityId = (target as? RemoteTarget.Activity)?.id
        // #369: a sequence press/hold runs its steps here, as the hub runs
        // them for the physical remote.
        fun runSequence(sequenceId: Int): Boolean {
            val snapshot = _uiState.value.configSnapshot ?: return false
            val steps = ActivityGraphBuilder.sequenceSteps(snapshot, activityId, sequenceId) ?: return false
            runSteps(steps, activityId)
            return true
        }
        val holdSeqId = resolved.holdSequenceId
        val holdDevId = resolved.holdDeviceId
        val holdCmd = resolved.holdCommand
        if (longPress && resolved.hasHold) {
            if (holdSeqId != null) {
                if (runSequence(holdSeqId)) return
            } else if (!holdDevId.isNullOrBlank() && !holdCmd.isNullOrBlank()) {
                dispatchCommand(
                    deviceId = holdDevId,
                    deviceName = resolved.holdDeviceName ?: resolved.pressDeviceName,
                    commandName = holdCmd,
                    functionId = resolved.holdFunctionId,
                    activityId = activityId,
                )
                return
            }
        }
        val pressSeqId = resolved.pressSequenceId
        if (pressSeqId != null) {
            runSequence(pressSeqId)
        } else if (resolved.pressDeviceId.isNotBlank() && resolved.pressCommand.isNotBlank()) {
            dispatchCommand(
                deviceId = resolved.pressDeviceId,
                deviceName = resolved.pressDeviceName,
                commandName = resolved.pressCommand,
                functionId = resolved.pressFunctionId,
                activityId = activityId,
            )
        }
    }

    /**
     * Finger is still down on a repeatable key (volume, channel, D-pad). Uses the hub's native
     * HBus press-and-hold when the socket is up; otherwise repeats single sends.
     */
    fun startHold(target: RemoteTarget, buttonKey: String) {
        stopHold()
        val resolved = _uiState.value.keyMap(target)[buttonKey] ?: return
        // A sequence press runs once; holding must not repeat it.
        if (resolved.pressSequenceId != null) return
        if (_uiState.value.hbusConnected) {
            hbusHold = resolved
            hbusClient.startButtonHold(resolved.pressDeviceId, resolved.pressCommand)
        } else {
            repeatJob = viewModelScope.launch {
                while (isActive) {
                    delay(REPEAT_INTERVAL_MS)
                    pressKey(target, buttonKey)
                }
            }
        }
    }

    fun stopHold() {
        repeatJob?.cancel()
        repeatJob = null
        hbusHold?.let { hbusClient.stopButtonHold(it.pressDeviceId, it.pressCommand) }
        hbusHold = null
    }

    fun powerOffDevice(deviceId: String) {
        val device = _uiState.value.device(deviceId) ?: return
        val cmd = RemoteLayout.matchCommand(device.commands, RemoteLayout.POWER_ALIASES)
        if (cmd == null) {
            showMessage("${device.name} has no power command")
            return
        }
        dispatchCommand(device.id, device.name, cmd.name, cmd.functionId, activityId = null)
    }

    fun setSleepTimer(minutes: Int) = sleepTimerCommand(minutes * 60)

    fun cancelSleepTimer() = sleepTimerCommand(-1)

    /** The hub owns the timer (it keeps running with the app closed); the app only sets and shows it. */
    private fun sleepTimerCommand(seconds: Int) {
        if (!_uiState.value.hbusConnected) {
            showMessage("The sleep timer needs live updates, which are reconnecting. Try again in a moment.", isError = true)
            scheduleHbusReconnect()
            return
        }
        viewModelScope.launch {
            val reply = hbusClient.request(
                "harmony.engine?setsleeptimer",
                JsonObject(mapOf("interval" to JsonPrimitive(seconds))),
            )
            val error = ((reply?.get("data") as? JsonObject)?.get("error") as? JsonObject)?.get("msg")?.jsonPrimitive?.content
            when {
                reply == null -> showMessage("Your hub didn't answer. Try again.", isError = true)
                error != null -> showMessage(error.replaceFirstChar { it.uppercase() }, isError = true)
                seconds < 0 -> {
                    _uiState.update { it.copy(sleepTimerEndsAtMillis = null) }
                    showMessage("Sleep timer off")
                }
                else -> {
                    _uiState.update { it.copy(sleepTimerEndsAtMillis = System.currentTimeMillis() + seconds * 1000L) }
                    showMessage("Everything turns off in ${seconds / 60} min")
                }
            }
        }
    }

    /**
     * The hub's own Help: re-sends discrete power and input for every device in the activity,
     * using the hub's tracked device states, so toggle-only devices are handled correctly.
     */
    fun runHubHelp(activityId: String) {
        if (!_uiState.value.hbusConnected) {
            showMessage("Help needs live updates, which are reconnecting. Try again in a moment.", isError = true)
            scheduleHbusReconnect()
            return
        }
        showMessage("Resending power and inputs to every device…")
        viewModelScope.launch {
            val reply = requestHubHelp(activityId, hbusClient::request)
            val code = reply?.get("code")?.jsonPrimitive?.content
            if (reply != null && code != null && code != "200") {
                showMessage("Help didn't run — ${reply["msg"]?.jsonPrimitive?.content ?: "hub error $code"}", isError = true)
            }
        }
    }

    /** Returns through [onSaved] only after the hub saved DeviceList and reloaded its engine. */
    fun saveDeviceSettings(deviceId: String, settings: DeviceSettings, onSaved: () -> Unit) {
        val state = _uiState.value
        val endpoint = state.activeEndpoint ?: return
        if (state.deviceSettingsSaving) return
        val problems = DeviceSettingsModel.validate(settings, state.deviceCommandNames(deviceId))
        if (problems.isNotEmpty()) {
            showMessage(problems.first(), isError = true)
            return
        }
        val name = state.device(deviceId)?.name ?: "the device"
        _uiState.update { it.copy(deviceSettingsSaving = true) }
        viewModelScope.launch {
            runCatching {
                restClient.saveDeviceSettings(endpoint, deviceId, settings)
                reloadConfig(endpoint)
            }.onSuccess {
                _uiState.update { it.copy(deviceSettingsSaving = false) }
                showMessage("Saved settings for $name")
                onSaved()
            }.onFailure { err ->
                _uiState.update { it.copy(deviceSettingsSaving = false) }
                val notSupported = (err as? app.melodious.protocol.rest.HubApiException)?.statusCode == 404
                showMessage(
                    if (notSupported) "Your hub's firmware doesn't support device settings yet. Update the hub and try again."
                    else "Hub didn't save the settings — ${friendlyError(err)}",
                    isError = true,
                )
            }
        }
    }

    /** A best-effort check for device screens when the maps don't tell us what remotes can do. */
    suspend fun readPairedRemoteEquadIds(endpoint: HubEndpoint): List<String> =
        try {
            restClient.getPairedRemoteEquadIds(endpoint)
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (_: Exception) {
            emptyList()
        }

    /** Makes, rebuilds or removes a device's remote screen. The hub builds it from the device's commands. */
    fun saveDeviceScreen(deviceId: String, remove: Boolean) = writeDeviceScreen(deviceId, remove = remove)

    fun saveDeviceKeys(
        deviceId: String,
        changes: Map<String, String?> = emptyMap(),
        reset: Boolean = false,
        onSaved: () -> Unit = {},
        onError: ((String) -> Unit)? = null,
    ) = writeDeviceScreen(deviceId, changes = changes, reset = reset, onSaved = onSaved, onError = onError)

    /** Row edits for a device's screen (#310): name, icon, place and hidden rows. */
    fun saveDeviceScreenRows(
        deviceId: String,
        rows: List<DeviceScreenRow>,
        onSaved: () -> Unit = {},
        onError: ((String) -> Unit)? = null,
    ) = writeDeviceScreen(deviceId, rows = rows, onSaved = onSaved, onError = onError)

    private fun writeDeviceScreen(
        deviceId: String,
        remove: Boolean = false,
        changes: Map<String, String?>? = null,
        reset: Boolean = false,
        rows: List<DeviceScreenRow>? = null,
        onSaved: () -> Unit = {},
        onError: ((String) -> Unit)? = null,
    ) {
        val state = _uiState.value
        val endpoint = state.activeEndpoint ?: return
        if (state.deviceScreenSaving) return
        val name = state.device(deviceId)?.name ?: "the device"
        _uiState.update { it.copy(deviceScreenSaving = true) }
        viewModelScope.launch {
            runCatching {
                val result = when {
                    rows != null -> restClient.saveDeviceScreenRows(endpoint, deviceId, rows)
                    changes == null -> restClient.saveDeviceScreen(endpoint, deviceId, remove)
                    else -> restClient.saveDeviceKeys(endpoint, deviceId, changes, reset)
                }
                if (changes != null && (result["keysEdited"] as? JsonPrimitive)?.booleanOrNull != true) {
                    error("Update the hub to edit remote screen keys.")
                }
                if (rows != null && (result["rowsEdited"] as? JsonPrimitive)?.booleanOrNull != true) {
                    error("Update the hub to edit remote screen rows.")
                }
                reloadConfig(endpoint)
                result
            }.onSuccess { result ->
                if (_uiState.value.activeEndpoint != endpoint) return@onSuccess
                _uiState.update { it.copy(deviceScreenSaving = false) }
                onSaved()
                val changed = (result["changed"] as? JsonPrimitive)?.booleanOrNull ?: true
                val keys = (result["hardKeys"] as? JsonArray)?.size ?: 0
                val onScreen = (result["onScreen"] as? JsonPrimitive)?.intOrNull ?: 0
                showMessage(
                    when {
                        rows != null && !changed -> "Remote screen rows are already up to date."
                        rows != null -> "Remote screen rows saved. ${DeviceTouchScreens.SYNC_NOTE}"
                        changes != null && !changed -> "Remote screen keys are already up to date."
                        reset -> "Keys reset. ${DeviceTouchScreens.SYNC_NOTE}"
                        changes != null -> "Remote screen keys saved. ${DeviceTouchScreens.SYNC_NOTE}"
                        !changed && remove -> "$name has no remote screen"
                        !changed -> "$name's remote screen is already up to date"
                        remove -> "Removed $name's remote screen. Remotes with a screen pick this up by themselves."
                        else -> "$name's remote screen: $keys hard key${if (keys == 1) "" else "s"}, " +
                            "$onScreen on-screen button${if (onScreen == 1) "" else "s"}. Remotes with a screen pick it up by themselves."
                    }
                )
            }.onFailure { err ->
                if (_uiState.value.activeEndpoint != endpoint) return@onFailure
                _uiState.update { it.copy(deviceScreenSaving = false) }
                val message = when ((err as? HubApiException)?.statusCode) {
                        404 -> "Your hub's firmware doesn't build remote screens yet. Update the hub and try again."
                        400, 422 -> err.message ?: "The remote screen was not saved."
                        else -> "Hub didn't save the remote screen — ${friendlyError(err)}"
                }
                if (onError != null) onError(message) else showMessage(message, isError = true)
            }
        }
    }

    fun openTouchEditor(activityId: String) {
        val snapshot = _uiState.value.configSnapshot ?: return
        _uiState.update {
            it.copy(touchDraft = TouchScreenGraph.read(snapshot, activityId), touchDraftDirty = false, touchSaving = false)
        }
    }

    fun updateTouchDraft(draft: TouchScreenDraft) {
        _uiState.update { it.copy(touchDraft = draft, touchDraftDirty = true) }
    }

    fun closeTouchEditor() {
        _uiState.update { it.copy(touchDraft = null, touchDraftDirty = false, touchSaving = false) }
    }

    /** Same transactional path as the activity editor: the hub must accept it before the editor closes. */
    fun saveTouchDraft() {
        val state = _uiState.value
        val snapshot = state.configSnapshot ?: return
        val endpoint = state.activeEndpoint ?: return
        val draft = state.touchDraft ?: return
        if (state.touchSaving) return
        val built = runCatching { TouchScreenGraph.build(snapshot, draft) }.getOrElse {
            showMessage(it.message ?: "Couldn't build the on-screen buttons", isError = true)
            return
        }
        _uiState.update { it.copy(touchSaving = true) }
        viewModelScope.launch {
            runCatching {
                restClient.saveActivityGraph(endpoint, snapshot.revision, built, syncRemote = true)
                reloadConfig(endpoint)
            }.onSuccess {
                _uiState.update { it.copy(touchDraft = null, touchDraftDirty = false, touchSaving = false) }
                showMessage("Saved on-screen buttons for ${built.name.ifBlank { "this activity" }}")
            }.onFailure { err ->
                _uiState.update { it.copy(touchSaving = false) }
                showMessage("Hub didn't save the buttons — ${friendlyError(err)}", isError = true)
            }
        }
    }

    // ========================================================================
    // Favorite channels and action tiles
    // ========================================================================

    /** Opens the editor for the device this activity changes channels on, and asks the hub for its list. */
    fun openFavorites(activityId: String) {
        val state = _uiState.value
        val endpoint = state.activeEndpoint ?: return
        val activity = state.activity(activityId) ?: return
        val deviceId = Favorites.channelDeviceId(activity)
        val opened = FavoritesUiState(activityId = activityId, deviceId = deviceId, loading = deviceId.isNotEmpty())
        _uiState.update { it.copy(favorites = if (deviceId.isEmpty()) opened.copy(blocked = FavoritesUiState.NO_DEVICE) else opened) }
        if (deviceId.isEmpty()) return
        viewModelScope.launch {
            val result = runCatching { Favorites.fromReply(restClient.getFavorites(endpoint, deviceId)) }
            _uiState.update { current ->
                val open = current.favorites?.takeIf { it.activityId == activityId && it.deviceId == deviceId } ?: return@update current
                current.copy(
                    favorites = result.fold(
                        onSuccess = { reply ->
                            if (!reply.exists && !reply.canCreate) {
                                open.copy(loading = false, blocked = reply.reason.ifBlank { "This device can't have favorite channels." })
                            } else open.loaded(reply)
                        },
                        onFailure = { err ->
                            open.copy(
                                loading = false,
                                blocked = if ((err as? HubApiException)?.statusCode == 404) FavoritesUiState.OLD_HUB
                                else "Couldn't read the favorite channels: ${friendlyError(err)}",
                            )
                        },
                    ),
                )
            }
        }
    }

    fun updateFavorites(list: List<Favorite>) {
        _uiState.update { it.copy(favorites = it.favorites?.copy(list = list)) }
    }

    fun closeFavorites() {
        _uiState.update { it.copy(favorites = null) }
    }

    fun saveFavorites() {
        val state = _uiState.value
        val endpoint = state.activeEndpoint ?: return
        val open = state.favorites ?: return
        if (open.saving || !open.dirty) return
        val body = Favorites.saveBody(open.deviceId, open.reply?.etag.orEmpty(), open.list)
        if (body.toString().toByteArray(Charsets.UTF_8).size > 1000 * 1000) {
            showMessage("That's too many new pictures for one save. Save with fewer, then add the rest.", isError = true)
            return
        }
        _uiState.update { it.copy(favorites = open.copy(saving = true)) }
        viewModelScope.launch {
            runCatching { Favorites.fromReply(restClient.saveFavorites(endpoint, body)) }
                .onSuccess { reply ->
                    _uiState.update { current ->
                        val now = current.favorites?.takeIf { it.deviceId == open.deviceId } ?: return@update current
                        current.copy(favorites = now.loaded(reply))
                    }
                    showMessage("Saved. The remote gets the favorites when it next syncs.")
                }
                .onFailure { err ->
                    _uiState.update { it.copy(favorites = it.favorites?.copy(saving = false)) }
                    showMessage("Couldn't save the favorites: ${friendlyError(err)}", isError = true)
                }
        }
    }

    /** A stored favorite logo ("ci_<uuid>") from the hub, or null. Cached like activity icons. */
    suspend fun favoriteLogo(name: String): androidx.compose.ui.graphics.ImageBitmap? {
        if (name.isEmpty()) return null
        val endpoint = _uiState.value.activeEndpoint ?: return null
        val key = "${endpoint.host}:${endpoint.webUiPort}/$name"
        synchronized(activityImages) { activityImages[key]?.let { return it } }
        val bitmap = runCatching { restClient.getRemoteImage(endpoint, name) }.getOrNull()?.let { bytes ->
            kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Default) {
                android.graphics.BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
            }?.asImageBitmap()
        }
        if (bitmap != null) synchronized(activityImages) { activityImages[key] = bitmap }
        return bitmap
    }

    /**
     * A picked picture as a logo: scaled to fit a [Favorites.LOGO_SIZE] square, centred, the rest
     * clear, as a PNG data URL (what the hub takes). Null when it isn't a picture.
     */
    suspend fun logoFromPicture(uri: android.net.Uri): String? = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
        runCatching {
            val resolver = getApplication<Application>().contentResolver
            val source = resolver.openInputStream(uri)?.use(android.graphics.BitmapFactory::decodeStream) ?: return@runCatching null
            val size = Favorites.LOGO_SIZE
            val (x, y, w, h) = Favorites.fitRect(source.width, source.height).toList()
            val square = android.graphics.Bitmap.createBitmap(size, size, android.graphics.Bitmap.Config.ARGB_8888)
            android.graphics.Canvas(square).drawBitmap(
                source, null, android.graphics.Rect(x, y, x + w, y + h),
                android.graphics.Paint(android.graphics.Paint.FILTER_BITMAP_FLAG or android.graphics.Paint.ANTI_ALIAS_FLAG),
            )
            val out = java.io.ByteArrayOutputStream()
            square.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, out)
            "data:image/png;base64," + android.util.Base64.encodeToString(out.toByteArray(), android.util.Base64.NO_WRAP)
        }.getOrNull()
    }

    fun pressSoftButton(activityId: String, button: SoftButton) {
        if (button.steps.isNotEmpty()) runSteps(button.steps, activityId)
        else dispatchCommand(button.deviceId, button.deviceName, button.command, button.functionId, activityId = activityId)
    }

    private var sequenceJob: Job? = null

    /** Runs a sequence's steps in order; starting another sequence cancels the one in progress. */
    fun runSteps(steps: List<SequenceStep>, activityId: String? = null) {
        sequenceJob?.cancel()
        sequenceJob = viewModelScope.launch {
            for (step in steps) {
                when (step) {
                    is SequenceStep.Delay -> delay((step.seconds * 1000).toLong().coerceIn(0, 60_000))
                    is SequenceStep.Command -> {
                        val device = _uiState.value.device(step.deviceId)
                        dispatchCommand(step.deviceId, device?.name ?: "Device", step.command, step.functionId, activityId)
                        delay(SEQUENCE_MIN_GAP_MS)
                    }
                }
            }
        }
    }

    /** Fix it: re-send one command and confirm it, since the user can't see IR going out. */
    fun sendFix(deviceId: String, command: DeviceCommand) {
        val device = _uiState.value.device(deviceId) ?: return
        dispatchCommand(device.id, device.name, command.name, command.functionId, activityId = null, successMessage = "Sent ${command.name} to ${device.name}")
    }

    /** Fix it › the correction that sends nothing: ask the hub what it believes each device is on. */
    fun refreshTrackedInputs() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        viewModelScope.launch {
            val tracked = runCatching { restClient.getDeviceState(endpoint) }.getOrNull() ?: return@launch
            _uiState.update { it.copy(trackedInputs = tracked) }
        }
    }

    /** Fix it › "It's really on …": tells the hub the truth. No infrared, no Bluetooth, no network command. */
    fun setTrackedInput(deviceId: String, value: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        val name = _uiState.value.device(deviceId)?.name ?: "the device"
        viewModelScope.launch {
            runCatching { restClient.setTrackedState(endpoint, deviceId, value) }
                .onSuccess {
                    _uiState.update { state ->
                        state.copy(trackedInputs = (state.trackedInputs ?: emptyMap()) + (deviceId to value))
                    }
                    showMessage("The hub now knows $name is on $value. Nothing was sent.")
                }
                .onFailure { err ->
                    showMessage("Couldn't tell the hub — ${friendlyError(err)}", isError = true)
                }
        }
    }

    /** Home-control devices the Logitech app added (#352): the hub's own list, with what a removal
     *  would clear. A hub without the route leaves the list empty, so the group simply doesn't show. */
    fun refreshHomeControlDevices() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        viewModelScope.launch {
            val devices = runCatching { restClient.getHomeControlDevices(endpoint) }.getOrNull() ?: return@launch
            if (_uiState.value.activeEndpoint != endpoint) return@launch
            _uiState.update { it.copy(homeControlDevices = devices) }
        }
    }

    /** Removes one of those devices and every reference to it. The hub does the whole removal in one
     *  transaction, so a failure leaves the device exactly as it was. */
    fun removeHomeControlDevice(deviceId: String) {
        val state = _uiState.value
        val endpoint = state.activeEndpoint ?: return
        if (state.homeControlRemoving) return
        val name = state.homeControlDevices?.firstOrNull { it.id == deviceId }?.name ?: "the device"
        _uiState.update { it.copy(homeControlRemoving = true) }
        viewModelScope.launch {
            runCatching { restClient.removeHomeControlDevice(endpoint, deviceId) }
                .onSuccess {
                    if (_uiState.value.activeEndpoint != endpoint) return@onSuccess
                    _uiState.update { it.copy(homeControlRemoving = false) }
                    showMessage("Removed $name")
                    refreshHomeControlDevices()
                    reloadConfig(endpoint)
                }
                .onFailure { err ->
                    if (_uiState.value.activeEndpoint != endpoint) return@onFailure
                    _uiState.update { it.copy(homeControlRemoving = false) }
                    showMessage("Hub didn't remove $name — ${friendlyError(err)}", isError = true)
                }
        }
    }

    /** Adds a removed home-control device back (#504) by clearing its recorded removal, so a
     *  bridge that still reports it keeps it. References its removal cleared stay cleared. */
    fun restoreHomeControlDevice(deviceId: String) {
        val state = _uiState.value
        val endpoint = state.activeEndpoint ?: return
        if (state.homeControlRemoving) return
        val name = state.homeControlDevices?.firstOrNull { it.id == deviceId }?.name ?: "the device"
        _uiState.update { it.copy(homeControlRemoving = true) }
        viewModelScope.launch {
            runCatching { restClient.restoreHomeControlDevice(endpoint, deviceId) }
                .onSuccess {
                    if (_uiState.value.activeEndpoint != endpoint) return@onSuccess
                    _uiState.update { it.copy(homeControlRemoving = false) }
                    showMessage("Added $name back")
                    refreshHomeControlDevices()
                    reloadConfig(endpoint)
                }
                .onFailure { err ->
                    if (_uiState.value.activeEndpoint != endpoint) return@onFailure
                    _uiState.update { it.copy(homeControlRemoving = false) }
                    showMessage("Hub didn't add $name back — ${friendlyError(err)}", isError = true)
                }
        }
    }

    /** Fix it › Resend everything: power-on then input for each device, spaced so slow IR receivers keep up. */
    fun sendFixes(fixes: List<Pair<String, DeviceCommand>>) {
        viewModelScope.launch {
            fixes.forEachIndexed { i, (deviceId, command) ->
                if (i > 0) delay(FIX_GAP_MS)
                val device = _uiState.value.device(deviceId) ?: return@forEachIndexed
                dispatchCommand(device.id, device.name, command.name, command.functionId, activityId = null)
            }
            showMessage("Resent power and inputs")
        }
    }

    fun sendDeviceCommand(deviceId: String, commandName: String) {
        val device = _uiState.value.device(deviceId) ?: return
        val cmd = device.commands.firstOrNull { it.name == commandName }
        dispatchCommand(device.id, device.name, commandName, cmd?.functionId ?: 0, activityId = null)
    }

    /** Phone volume rocker. Returns true when the press was consumed. */
    fun handleHardwareVolumeKey(isVolumeUp: Boolean): Boolean {
        val state = _uiState.value
        if (!state.volumeKeysEnabled || !state.isConnected) return false
        val target = visibleRemoteTarget
            ?: state.runningActivity?.let { RemoteTarget.Activity(it.id) }
            ?: return false
        val key = if (isVolumeUp) "VolumeUp" else "VolumeDown"
        if (key !in state.keyMap(target)) return false
        pressKey(target, key)
        return true
    }

    private fun dispatchCommand(
        deviceId: String,
        deviceName: String,
        commandName: String,
        functionId: Int,
        activityId: String?,
        successMessage: String? = null,
    ) {
        val endpoint = _uiState.value.activeEndpoint
        if (endpoint == null || !_uiState.value.isConnected) {
            showMessage("Not connected to your hub", isError = true)
            return
        }
        val entryId = ids.incrementAndGet()
        val entry = SendLogEntry(
            id = entryId,
            timestamp = SimpleDateFormat("HH:mm:ss", Locale.US).format(Date()),
            targetName = deviceName,
            commandName = commandName,
            status = SendStatus.PENDING,
        )
        _uiState.update { it.copy(sendLog = (listOf(entry) + it.sendLog).take(SEND_LOG_LIMIT)) }

        viewModelScope.launch {
            val result = runCatching {
                restClient.irSend(
                    endpoint = endpoint,
                    deviceId = deviceId,
                    command = commandName,
                    functionId = functionId,
                    activityId = activityId,
                )
            }
            _uiState.update { state ->
                state.copy(sendLog = state.sendLog.map {
                    if (it.id != entryId) it else it.copy(
                        status = if (result.isSuccess) SendStatus.OK else SendStatus.FAILED,
                        error = result.exceptionOrNull()?.let(::friendlyError),
                    )
                })
            }
            if (result.isSuccess && successMessage != null) showMessage(successMessage)
            result.onFailure {
                stopHold()
                showMessage("Couldn't send $commandName to $deviceName — ${friendlyError(it)}", isError = true)
            }
        }
    }

    // ========================================================================
    // Activities
    // ========================================================================

    fun startActivity(activityId: String) {
        val state = _uiState.value
        val endpoint = state.activeEndpoint
        if (endpoint == null || !state.isConnected) {
            showMessage("Not connected to your hub", isError = true)
            return
        }
        val name = state.activity(activityId)?.name
        _uiState.update { it.copy(pendingActivityId = activityId) }
        viewModelScope.launch {
            runCatching { restClient.runActivity(endpoint, activityId) }
                .onSuccess {
                    // Accepted, not finished: wait for the hub's own state to confirm. If it never
                    // does (missed push, slow devices), stop waiting and show whatever the hub says.
                    delay(PENDING_TIMEOUT_MS)
                    if (_uiState.value.pendingActivityId == activityId) {
                        _uiState.update { it.copy(pendingActivityId = null) }
                        runCatching { restClient.getActivityState(endpoint) }.onSuccess { applyHubState(it, status = null) }
                    }
                }
                .onFailure { err ->
                    _uiState.update { it.copy(pendingActivityId = null) }
                    val what = if (activityId == "-1") "turn everything off" else "start ${name ?: "the activity"}"
                    showMessage("Couldn't $what — ${friendlyError(err)}", isError = true)
                }
        }
    }

    fun powerOff() = startActivity("-1")

    fun openNewActivityWizard() {
        val devices = _uiState.value.devices
        val defaultRoles = buildList {
            devices.firstOrNull { it.type.contains("Television", ignoreCase = true) }?.let {
                add(WizardRoleDraft("DisplayActivityRole", it.id, it.inputs.firstOrNull(),
                    ActivityGraphBuilder.defaultPowerDelay("DisplayActivityRole")))
            }
            devices.firstOrNull { it.type.contains("Amplifier", ignoreCase = true) }?.let {
                add(WizardRoleDraft("VolumeActivityRole", it.id, it.inputs.firstOrNull(),
                    ActivityGraphBuilder.defaultPowerDelay("VolumeActivityRole")))
            }
        }
        _uiState.update {
            it.copy(
                wizardOpen = true,
                wizardStep = 0,
                wizardSaving = false,
                wizardDraft = ActivityWizardDraft(
                    editActivityId = null,
                    name = "",
                    type = 1,
                    roles = defaultRoles,
                    buttons = ActivityGraphBuilder.deriveDefaultButtons(defaultRoles, devices),
                ),
            )
        }
    }

    fun openEditActivityWizard(activity: HubActivity, initialStep: Int = 0) {
        val snapshot = _uiState.value.configSnapshot ?: return
        val existing = ActivityGraphBuilder.resolveActivityButtons(snapshot, activity.id)
            .mapValues { (_, r) ->
                WizardButtonMapping(
                    deviceId = r.pressDeviceId,
                    commandName = r.pressCommand,
                    functionId = r.pressFunctionId,
                    holdDeviceId = r.holdDeviceId,
                    holdCommandName = r.holdCommand,
                    holdFunctionId = r.holdFunctionId,
                    doublePressDeviceId = r.doublePressDeviceId,
                    doublePressCommandName = r.doublePressCommand,
                    doublePressFunctionId = r.doublePressFunctionId,
                    pressSequenceId = r.pressSequenceId,
                    pressSequenceName = r.pressSequenceName,
                    holdSequenceId = r.holdSequenceId,
                    holdSequenceName = r.holdSequenceName,
                    source = ButtonMappingSource.EXISTING,
                )
            }
        val roles = activity.roles.map {
            WizardRoleDraft(
                roleType = it.roleType,
                deviceId = it.deviceId,
                input = it.selectedInput,
                powerDelay = it.nextDevicePowerOnDelay,
            )
        }
        // Carry the hub's current orders and start/end steps into the draft, so saving an
        // unrelated change never reorders devices or drops steps.
        val rawActivity = (snapshot.activityList["Activities"] as? kotlinx.serialization.json.JsonArray).orEmpty()
            .mapNotNull { it as? JsonObject }
            .firstOrNull { it["Id-"]?.jsonPrimitive?.content == activity.id }
        _uiState.update {
            it.copy(
                wizardOpen = true,
                wizardStep = initialStep.coerceIn(0, WIZARD_LAST_STEP),
                wizardSaving = false,
                wizardDraft = ActivityWizardDraft(
                    editActivityId = activity.id,
                    name = activity.name,
                    type = activity.type,
                    roles = roles,
                    // P06 #7: existing activities keep unmapped keys unmapped until Reset.
                    buttons = ActivityGraphBuilder.reconcileWizardButtons(existing, roles, snapshot.devices, fillDefaults = false),
                    powerOnOrder = activity.roles.sortedBy { r -> r.powerOnOrder }.map { r -> r.deviceId }.distinct(),
                    powerOffOrder = activity.roles.sortedBy { r -> r.powerOffOrder }.map { r -> r.deviceId }.distinct(),
                    enterSteps = ActivityGraphBuilder.parseActivityActions(rawActivity?.get("EnterActions")),
                    leaveSteps = ActivityGraphBuilder.parseActivityActions(rawActivity?.get("LeaveActions")),
                ),
            )
        }
    }

    fun closeActivityWizard() {
        _uiState.update { it.copy(wizardOpen = false, wizardSaving = false) }
    }

    fun setWizardStep(step: Int) {
        _uiState.update { it.copy(wizardStep = step.coerceIn(0, WIZARD_LAST_STEP)) }
    }

    fun updateWizardNameAndType(name: String, type: Int) {
        _uiState.update { it.copy(wizardDraft = it.wizardDraft.copy(name = name, type = type)) }
    }

    fun updateWizardPowerOrder(onOrder: List<String>, offOrder: List<String>) {
        _uiState.update { it.copy(wizardDraft = it.wizardDraft.copy(powerOnOrder = onOrder, powerOffOrder = offOrder)) }
    }

    /** Wait after a device turns on before the next one (NextDevicePowerOnDelay, ms). */
    fun updateWizardPowerDelay(deviceId: String, delayMs: Int?) {
        _uiState.update { s ->
            s.copy(wizardDraft = s.wizardDraft.copy(roles = s.wizardDraft.roles.map { if (it.deviceId == deviceId) it.copy(powerDelay = delayMs) else it }))
        }
    }

    fun updateWizardSteps(enter: List<SequenceStep>?, leave: List<SequenceStep>?) {
        _uiState.update { it.copy(wizardDraft = it.wizardDraft.copy(enterSteps = enter, leaveSteps = leave)) }
    }

    fun updateWizardRoles(newRoles: List<WizardRoleDraft>) {
        _uiState.update { state ->
            val isNew = state.wizardDraft.editActivityId.isNullOrBlank()
            // A job first assigned in a new activity starts with its default
            // power-on wait (§6.3); editing never defaults an unset wait.
            val roles = if (isNew) newRoles.map {
                if (it.powerDelay == null) it.copy(powerDelay = ActivityGraphBuilder.defaultPowerDelay(it.roleType)) else it
            } else newRoles
            state.copy(
                wizardDraft = state.wizardDraft.copy(
                    roles = roles,
                    buttons = ActivityGraphBuilder.reconcileWizardButtons(
                        buttons = state.wizardDraft.buttons,
                        roles = newRoles,
                        devices = state.devices,
                        fillDefaults = isNew,
                    ),
                )
            )
        }
    }

    fun updateWizardButtonMapping(buttonKey: String, mapping: WizardButtonMapping?) {
        _uiState.update { state ->
            val updated = state.wizardDraft.buttons.toMutableMap()
            if (mapping == null) updated.remove(buttonKey)
            else updated[buttonKey] = mapping.copy(source = ButtonMappingSource.USER)
            state.copy(wizardDraft = state.wizardDraft.copy(buttons = updated))
        }
    }

    fun resetWizardButtonsToDefaults() {
        _uiState.update { state ->
            // Keep EXISTING mappings (P06 #7); refresh defaults for the rest.
            val kept = state.wizardDraft.buttons.filterValues { it.source == ButtonMappingSource.EXISTING }
            state.copy(
                wizardDraft = state.wizardDraft.copy(
                    buttons = ActivityGraphBuilder.reconcileWizardButtons(
                        buttons = kept,
                        roles = state.wizardDraft.roles,
                        devices = state.devices,
                        fillDefaults = true,
                    )
                )
            )
        }
    }

    /** Saves to the hub first; the editor only closes once the hub has accepted the change. */
    fun saveWizardActivity() {
        val state = _uiState.value
        val snapshot = state.configSnapshot ?: return
        val endpoint = state.activeEndpoint ?: return
        if (state.wizardSaving) return
        val draft = state.wizardDraft
        _uiState.update { it.copy(wizardSaving = true) }
        viewModelScope.launch {
            runCatching {
                val remotes = runCatching { restClient.getPairedRemoteEquadIds(endpoint) }.getOrDefault(emptyList())
                val built = ActivityGraphBuilder.buildActivityGraph(snapshot, draft, remotes = remotes)
                restClient.saveActivityGraph(endpoint, snapshot.revision, built, syncRemote = true)
                reloadConfig(endpoint)
                built
            }.onSuccess { built ->
                _uiState.update { it.copy(wizardOpen = false, wizardSaving = false) }
                showMessage("Saved “${built.name}”")
            }.onFailure { err ->
                _uiState.update { it.copy(wizardSaving = false) }
                showMessage("Hub didn't save the activity — ${friendlyError(err)}", isError = true)
            }
        }
    }

    fun deleteActivity(activityId: String) {
        val state = _uiState.value
        val snapshot = state.configSnapshot ?: return
        val endpoint = state.activeEndpoint ?: return
        if (activityId == state.currentActivityId) {
            showMessage("Turn the activity off before deleting it", isError = true)
            return
        }
        val name = state.activity(activityId)?.name ?: "activity"
        val built = ActivityGraphBuilder.buildDeleteActivityGraph(snapshot, activityId)
        viewModelScope.launch {
            runCatching {
                restClient.saveActivityGraph(endpoint, snapshot.revision, built, syncRemote = true)
                reloadConfig(endpoint)
            }.onSuccess {
                showMessage("Deleted $name")
            }.onFailure { err ->
                showMessage("Couldn't delete $name — ${friendlyError(err)}", isError = true)
            }
        }
    }

    // ========================================================================
    // IR tools
    // ========================================================================

    fun captureIrFromRemote(timeoutSeconds: Int = 8) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        _uiState.update { it.copy(irCapturing = true, lastIrCapture = null) }
        viewModelScope.launch {
            runCatching { restClient.captureIrSignal(endpoint, timeoutSeconds) }
                .onSuccess { analysis ->
                    _uiState.update { it.copy(irCapturing = false, lastIrCapture = analysis) }
                    if (analysis.empty) showMessage("Didn't hear anything. Point the remote at the hub and try again.")
                }
                .onFailure { err ->
                    _uiState.update { it.copy(irCapturing = false) }
                    showMessage("Learning failed — ${friendlyError(err)}", isError = true)
                }
        }
    }

    fun clearIrCapture() {
        _uiState.update { it.copy(lastIrCapture = null) }
    }

    fun testLearnedCommand(deviceId: String, name: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        val cap = _uiState.value.lastIrCapture ?: return
        viewModelScope.launch {
            runCatching {
                restClient.testLearnedIr(
                    endpoint, deviceId, name.ifBlank { "Test" }, cap.mode,
                    raw = cap.raw, keycode = cap.keycode, nec = cap.nec, protocol = cap.protocolId.toString(),
                )
            }.onSuccess { showMessage("Test signal sent") }
                .onFailure { showMessage("Test failed — ${friendlyError(it)}", isError = true) }
        }
    }

    fun saveLearnedCommand(deviceId: String, name: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        val cap = _uiState.value.lastIrCapture ?: return
        val cleanName = name.trim()
        if (cleanName.isEmpty()) return
        _uiState.update { it.copy(irBusy = true) }
        viewModelScope.launch {
            runCatching {
                restClient.saveIrCommand(
                    endpoint, deviceId, cleanName, cap.mode,
                    raw = cap.raw, keycode = cap.keycode, nec = cap.nec, protocol = cap.protocolId.toString(),
                )
                reloadConfig(endpoint)
            }.onSuccess {
                _uiState.update { it.copy(irBusy = false, lastIrCapture = null) }
                showMessage("Saved “$cleanName”")
            }.onFailure { err ->
                _uiState.update { it.copy(irBusy = false) }
                showMessage("Couldn't save — ${friendlyError(err)}", isError = true)
            }
        }
    }

    /** Returns false (and shows why) when the text has no importable rows. */
    fun importIrPayload(deviceId: String, rawText: String): Boolean {
        val endpoint = _uiState.value.activeEndpoint ?: return false
        var payload = rawText
        var rows = IrProtocolTools.parseIrdbLines(rawText).rows.size
        if (rows == 0) {
            val prontoRaw = IrProtocolTools.prontoToHubRaw(rawText)
            if (prontoRaw.isNotEmpty()) {
                payload = "ProntoImported|raw|$prontoRaw"
                rows = 1
            }
        }
        if (rows == 0) {
            showMessage("No codes found. Paste IRDB CSV, name|mode|code lines, or Pronto hex.", isError = true)
            return false
        }
        _uiState.update { it.copy(irBusy = true) }
        viewModelScope.launch {
            runCatching {
                restClient.importIrdbCommands(endpoint, deviceId, payload)
                reloadConfig(endpoint)
            }.onSuccess {
                _uiState.update { it.copy(irBusy = false) }
                showMessage("Imported $rows command${if (rows == 1) "" else "s"}")
            }.onFailure { err ->
                _uiState.update { it.copy(irBusy = false) }
                showMessage("Import failed — ${friendlyError(err)}", isError = true)
            }
        }
        return true
    }

    fun runBatchSweep(deviceId: String, commands: List<String>, delayMs: Int = 120) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        val runId = IrProtocolTools.makeRunId("android_sweep")
        _uiState.update {
            it.copy(activeBatchRunId = runId, batchSweepStatus = "Sending ${commands.size} commands…")
        }
        viewModelScope.launch {
            runCatching { restClient.irBatchSend(endpoint, deviceId, commands, delayMs, dryRun = false, runId = runId) }
                .onSuccess {
                    _uiState.update {
                        it.copy(activeBatchRunId = null, batchSweepStatus = "Finished sending ${commands.size} commands.")
                    }
                }
                .onFailure { err ->
                    _uiState.update {
                        it.copy(
                            activeBatchRunId = null,
                            batchSweepStatus = if (it.activeBatchRunId == null) it.batchSweepStatus
                            else "Stopped — ${friendlyError(err)}",
                        )
                    }
                }
        }
    }

    fun cancelBatchSweep() {
        val state = _uiState.value
        val runId = state.activeBatchRunId ?: return
        val endpoint = state.activeEndpoint ?: return
        _uiState.update { it.copy(activeBatchRunId = null, batchSweepStatus = "Cancelled.") }
        viewModelScope.launch { runCatching { restClient.irCancelBatch(endpoint, runId) } }
    }

    // ========================================================================
    // Bluetooth keyboard, hub LED, SSH recovery
    // ========================================================================

    // One bt-text post at a time, in the order the edits were made: the hub
    // types the FIFO in pipe order, so a correction post that overtook the
    // text it corrects would land inside that text instead of after it.
    private val btTextMutex = Mutex()

    fun sendBluetoothKeyboardText(text: String) {
        if (text.isEmpty()) return
        val endpoint = _uiState.value.activeEndpoint ?: return
        viewModelScope.launch {
            btTextMutex.withLock {
                runCatching { restClient.sendBtText(endpoint, text) }
                    .onFailure { showMessage("Couldn't type text — ${friendlyError(it)}", isError = true) }
            }
        }
    }

    fun sendBluetoothHidKey(keyCode: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        viewModelScope.launch {
            runCatching { restClient.btCall(endpoint, action = "report", type = BluetoothSetup.DEFAULT_PROFILE, code = keyCode) }
                .onFailure { showMessage("Couldn't send key — ${friendlyError(it)}", isError = true) }
        }
    }

    fun triggerBtPairing(profileType: String, displayName: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        val name = displayName.trim().ifEmpty { BluetoothSetup.DEFAULT_PAIRING_NAME }
        viewModelScope.launch {
            runCatching {
                restClient.btCall(
                    endpoint,
                    action = "pairing_on",
                    type = profileType,
                    name = name,
                )
            }
                .onSuccess { status ->
                    _uiState.update { it.copy(btAdapterStatus = status) }
                    if (status.error.isNotBlank()) showMessage(status.error, isError = true)
                    else showMessage("Pairing is on. Pick “$name” in your TV's Bluetooth settings.")
                }
                .onFailure { showMessage("Couldn't start pairing — ${friendlyError(it)}", isError = true) }
        }
    }

    fun stopBtPairing() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        launchBt("Couldn't stop pairing") {
            val status = restClient.btCall(endpoint, action = "pairing_off")
            _uiState.update { it.copy(btAdapterStatus = status, btStatusMessage = "Pairing mode stopped") }
        }
    }

    fun checkBtLink() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        launchBt("Couldn't check the Bluetooth link") {
            val status = restClient.btCall(endpoint, action = "status")
            _uiState.update {
                it.copy(
                    btAdapterStatus = status,
                    btRawOutput = status.rawOutput,
                    btStatusMessage = if (status.connected) {
                        "Authenticated HID link to ${status.detectedAddress}"
                    } else {
                        "No authenticated HID link detected"
                    },
                )
            }
        }
    }

    fun btAdapterStatus() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        launchBt("Couldn't read the adapter") {
            val status = restClient.btCall(endpoint, action = "adapter_status")
            _uiState.update {
                it.copy(
                    btAdapterStatus = status,
                    btRawOutput = status.rawOutput,
                    btStatusMessage = "Adapter status refreshed",
                )
            }
        }
    }

    fun btScan(ble: Boolean, timeoutSeconds: Int) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        launchBt("Couldn't scan for devices") {
            val status = restClient.btCall(
                endpoint,
                action = if (ble) "scan" else "classic_scan",
                timeoutSeconds = if (ble) timeoutSeconds else null,
            )
            _uiState.update {
                it.copy(
                    btRawOutput = status.rawOutput,
                    btStatusMessage = "${if (ble) "BLE" else "Classic"} scan complete",
                )
            }
        }
    }

    fun btConnect(profileType: String, address: String, pin: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (!BluetoothSetup.isValidAddress(address)) {
            showMessage("Enter a valid target address (AA:BB:CC:DD:EE:FF)", isError = true)
            return
        }
        if (!BluetoothSetup.isValidPin(pin)) {
            showMessage("PIN must be up to 16 digits", isError = true)
            return
        }
        launchBt("Couldn't connect") {
            val status = restClient.btCall(
                endpoint,
                action = "connect",
                type = profileType,
                bdaddr = address,
                pin = pin,
            )
            _uiState.update {
                it.copy(
                    btAdapterStatus = status,
                    btRawOutput = status.rawOutput,
                    btStatusMessage = if (status.connected) {
                        "Connected to ${BluetoothSetup.normalizeAddress(address)}"
                    } else {
                        "Connect accepted, but no stable authenticated link formed"
                    },
                )
            }
        }
    }

    fun btDisconnect(profileType: String, address: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (!BluetoothSetup.isValidAddressOrBlank(address)) {
            showMessage("Fix the target address or clear it to use the connected target", isError = true)
            return
        }
        launchBt("Couldn't disconnect") {
            val status = restClient.btCall(
                endpoint,
                action = "disconnect",
                type = profileType,
                bdaddr = address,
            )
            _uiState.update {
                it.copy(
                    btAdapterStatus = status,
                    btRawOutput = status.rawOutput,
                    btStatusMessage = "Disconnect requested",
                )
            }
        }
    }

    fun sendBtKey(profileType: String, code: String, address: String, gapMs: Int) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (code.isBlank()) {
            showMessage("Enter a key or combo to send", isError = true)
            return
        }
        launchBt("Couldn't send key") {
            val status = restClient.btCall(
                endpoint,
                action = "report",
                type = profileType,
                bdaddr = address,
                code = code.trim(),
                gapMs = gapMs,
            )
            _uiState.update {
                it.copy(
                    btAdapterStatus = status,
                    btStatusMessage = "Sent “${code.trim()}”",
                )
            }
        }
    }

    fun saveBtDevice(name: String, profileType: String, address: String, pressMs: Int = 5) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (!BluetoothSetup.isValidLabel(name)) {
            showMessage("Device name is required (no quotes, backslashes or control characters)", isError = true)
            return
        }
        if (!BluetoothSetup.isSupported(profileType)) {
            showMessage("Choose a supported keyboard profile", isError = true)
            return
        }
        if (!BluetoothSetup.isValidAddress(address)) {
            showMessage("Enter a valid Bluetooth address (AA:BB:CC:DD:EE:FF)", isError = true)
            return
        }
        launchBt("Couldn't save the device") {
            val msg = restClient.saveBtDevice(endpoint, name.trim(), profileType, address, pressMs)
            _uiState.update { it.copy(btStatusMessage = msg) }
            refreshHubDetails()
        }
    }

    fun saveBtDevicePress(device: app.melodious.protocol.model.SavedBtDevice, pressMs: Int) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        launchBt("Couldn't save the press duration") {
            val msg = restClient.updateBtDevicePress(endpoint, device, pressMs)
            _uiState.update { it.copy(btStatusMessage = msg) }
            refreshHubDetails()
        }
    }

    fun deleteBtDevice(deviceId: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        launchBt("Couldn't delete the device") {
            val msg = restClient.deleteBtDevice(endpoint, deviceId)
            _uiState.update { it.copy(btStatusMessage = msg) }
            refreshHubDetails()
        }
    }

    fun saveBtCommand(deviceId: String, name: String, script: String, delayMs: Int, oldName: String = "") {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (!BluetoothSetup.isValidLabel(name)) {
            showMessage("Command name is required (no quotes, backslashes or control characters)", isError = true)
            return
        }
        if (!BluetoothSetup.isValidScript(script)) {
            showMessage("Script must be non-empty and under 2048 characters, without control characters", isError = true)
            return
        }
        launchBt("Couldn't save the command") {
            val msg = restClient.saveBtCommand(endpoint, deviceId, name.trim(), script, delayMs, oldName)
            _uiState.update { it.copy(btStatusMessage = msg) }
            refreshHubDetails()
        }
    }

    fun deleteBtCommand(deviceId: String, command: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        launchBt("Couldn't delete the command") {
            val msg = restClient.deleteBtCommand(endpoint, deviceId, command)
            _uiState.update { it.copy(btStatusMessage = msg) }
            refreshHubDetails()
        }
    }

    fun sendSavedBtCommand(deviceId: String, command: String) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        launchBt("Couldn't send the command") {
            val msg = restClient.sendSavedBtCommand(endpoint, deviceId, command)
            _uiState.update { it.copy(btStatusMessage = msg) }
        }
    }

    fun setBtHarmonyDevice(deviceId: String, publish: Boolean) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        launchBt("Couldn't update the Harmony device") {
            restClient.setBtHarmonyDevice(endpoint, deviceId, publish)
            _uiState.update {
                it.copy(
                    btStatusMessage = if (publish) "Bluetooth target published as a Harmony device" else "Removed from Harmony",
                )
            }
            refreshHubDetails()
        }
    }

    private fun launchBt(errorPrefix: String, block: suspend () -> Unit) {
        if (_uiState.value.btBusy) return
        _uiState.update { it.copy(btBusy = true, btStatusError = false) }
        viewModelScope.launch {
            try {
                block()
            } catch (t: Throwable) {
                _uiState.update {
                    it.copy(
                        btStatusMessage = "$errorPrefix — ${friendlyError(t)}",
                        btStatusError = true,
                    )
                }
            } finally {
                _uiState.update { it.copy(btBusy = false) }
            }
        }
    }

    fun flashLocateHubLed() {
        val endpoint = _uiState.value.activeEndpoint ?: return
        viewModelScope.launch {
            // "find" lights the hub whatever night mode says; only a hub that advertises night mode has it
            runCatching { restClient.setHubLed(endpoint, findHubLedAction(_uiState.value.hubNightMode)) }
                .onSuccess { showMessage("Your hub's light is blinking") }
                .onFailure { showMessage("Couldn't blink the light — ${friendlyError(it)}", isError = true) }
        }
    }

    // ========================================================================
    // Back up and restore
    // ========================================================================

    /** Opens the screen clean and asks the hub what it offers and which hub it is. */
    fun openRestore() {
        val endpoint = _uiState.value.activeEndpoint
        _uiState.update { it.copy(restore = RestoreUiState()) }
        if (endpoint == null) return
        viewModelScope.launch {
            val support = restClient.getHubRestoreSupport(endpoint)
            _uiState.update {
                if (it.activeEndpoint?.isSameHubAs(endpoint) != true) it else it.copy(restore = it.restore.copy(support = support))
            }
        }
    }

    /** Reads the picked backup (at most the hub's 2 MiB) and checks its shape; nothing is sent. */
    fun pickRestoreFile(uri: android.net.Uri) {
        val resolver = getApplication<Application>().contentResolver
        viewModelScope.launch {
            val name = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                runCatching {
                    resolver.query(uri, arrayOf(android.provider.OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
                        if (c.moveToFirst()) c.getString(0) else null
                    }
                }.getOrNull()
            }?.ifBlank { null } ?: "the picked file"
            val text = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                runCatching {
                    resolver.openInputStream(uri)?.use { input ->
                        // One byte over the limit is enough to know it is too large.
                        val buffer = java.io.ByteArrayOutputStream()
                        val chunk = ByteArray(64 * 1024)
                        while (buffer.size() <= OwnerBundleRestore.MAX_IMPORT_BYTES + chunk.size) {
                            val n = input.read(chunk)
                            if (n < 0) break
                            buffer.write(chunk, 0, n)
                        }
                        buffer.toByteArray().toString(Charsets.UTF_8)
                    }
                }.getOrNull()
            }
            setRestoreFile(name, text)
        }
    }

    /** [text] is null when the file couldn't be read. */
    internal fun setRestoreFile(name: String, text: String?) {
        _uiState.update {
            it.copy(
                restore = it.restore.copy(
                    fileName = name,
                    bundle = text,
                    fileProblem = if (text == null) "Couldn't read $name." else OwnerBundleRestore.problem(text),
                    accounts = false,
                    devicesOnly = false,
                    error = null,
                    result = null,
                ),
            )
        }
    }

    fun setRestoreAccounts(on: Boolean) = _uiState.update { it.copy(restore = it.restore.copy(accounts = on)) }

    fun setRestoreDevicesOnly(on: Boolean) = _uiState.update { it.copy(restore = it.restore.copy(devicesOnly = on)) }

    fun runRestore() {
        val state = _uiState.value
        val endpoint = state.activeEndpoint ?: return
        val restore = state.restore
        val bundle = restore.bundle ?: return
        if (!restore.canRestore) return
        _uiState.update { it.copy(restore = it.restore.copy(busy = true, error = null, result = null)) }
        viewModelScope.launch {
            runCatching {
                restClient.restoreOwnerBundle(
                    endpoint, bundle.trim(),
                    accounts = restore.sendAccounts, devicesOnly = restore.devicesOnly,
                )
            }.onSuccess { result ->
                if (_uiState.value.activeEndpoint?.isSameHubAs(endpoint) != true) return@onSuccess
                _uiState.update { it.copy(restore = it.restore.copy(busy = false, result = result)) }
                // The hub reloads what it restored; a slow reload must not hide the result.
                runCatching { reloadConfig(endpoint) }
                refreshHubDetails()
            }.onFailure { err ->
                if (_uiState.value.activeEndpoint?.isSameHubAs(endpoint) != true) return@onFailure
                val message = when ((err as? HubApiException)?.statusCode) {
                    404 -> "This hub's software is too old to restore from the app. Update the hub, or restore from its web page."
                    400, 500, 503 -> err.message ?: "The hub refused the backup."
                    else -> "The hub didn't take the backup: ${friendlyError(err)}"
                }
                _uiState.update { it.copy(restore = it.restore.copy(busy = false, error = message)) }
            }
        }
    }

    /** Downloads the hub's full backup and writes it to the file the user chose. */
    fun saveBackup(uri: android.net.Uri) {
        val endpoint = _uiState.value.activeEndpoint ?: return
        if (_uiState.value.restore.savingBackup) return
        val resolver = getApplication<Application>().contentResolver
        _uiState.update { it.copy(restore = it.restore.copy(savingBackup = true)) }
        viewModelScope.launch {
            runCatching {
                val text = restClient.downloadOwnerBundle(endpoint)
                if (!text.trimStart().startsWith("{") || !text.contains("harmony-owner-bundle")) {
                    error("the hub didn't send a backup")
                }
                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                    (resolver.openOutputStream(uri, "wt") ?: error("the file couldn't be opened")).use { out ->
                        out.write(text.toByteArray(Charsets.UTF_8))
                    }
                }
                text.toByteArray(Charsets.UTF_8).size.toLong()
            }.onSuccess { bytes ->
                showMessage("Backup saved (${OwnerBundleRestore.formatBytes(bytes)}). It holds your Wi-Fi and MQTT passwords: keep it private.")
            }.onFailure { err ->
                showMessage("Couldn't save the backup: ${friendlyError(err)}", isError = true)
            }
            _uiState.update { it.copy(restore = it.restore.copy(savingBackup = false)) }
        }
    }

    fun runSshInspectHub(privateKeyPem: String) = runSsh("Inspecting hub…") { host ->
        sshProvisioner.inspectHubOverSsh(host, privateKeyPem)
    }

    fun runSshEmergencyResetAuth(privateKeyPem: String) = runSsh("Clearing sign-in lock…") { host ->
        sshProvisioner.resetWebUiAuthLockout(host, privateKeyPem)
    }

    fun runSshRestartServices(privateKeyPem: String) = runSsh("Restarting hub services…") { host ->
        sshProvisioner.restartBluetoothHelpers(host, privateKeyPem)
    }

    private fun runSsh(progress: String, block: suspend (String) -> Result<String>) {
        val host = (_uiState.value.activeEndpoint ?: prefs.savedEndpoint())?.host ?: run {
            showMessage("Set up a hub first", isError = true)
            return
        }
        if (_uiState.value.sshBusy) return
        _uiState.update { it.copy(sshBusy = true, sshConsoleOutput = progress) }
        viewModelScope.launch {
            val res = block(host)
            _uiState.update {
                it.copy(
                    sshBusy = false,
                    sshConsoleOutput = res.getOrElse { err -> "SSH error: ${err.message}" },
                )
            }
        }
    }

    override fun onCleared() {
        stopHold()
        hbusClient.disconnect()
        super.onCleared()
    }

    companion object {
        const val WIZARD_LAST_STEP = 4
        private const val REPEAT_INTERVAL_MS = 160L
        private const val SEND_LOG_LIMIT = 60
        private const val FIX_GAP_MS = 600L
        /** Gap after each command even without an explicit wait, so back-to-back IR isn't merged. */
        private const val SEQUENCE_MIN_GAP_MS = 250L
        private const val PENDING_TIMEOUT_MS = 90_000L
        private const val HA_STATE_POLL_MS = 3_000L
        const val STATUS_OFF = 0
        const val STATUS_STARTING = 1
        const val STATUS_RUNNING = 2
        const val STATUS_STOPPING = 3

        private fun savedRemoteMode(prefs: HubPrefs): RemoteMode =
            runCatching { RemoteMode.valueOf(prefs.remoteMode) }.getOrDefault(RemoteMode.BUTTONS)
                .takeUnless { it == RemoteMode.KEYBOARD } ?: RemoteMode.BUTTONS
        private const val HBUS_MIN_BACKOFF_MS = 3_000L
        private const val HBUS_MAX_BACKOFF_MS = 60_000L

        fun friendlyError(err: Throwable): String {
            val msg = err.message.orEmpty()
            return when {
                // HTTP 200 rejections (e.g. sent:false) already authenticated with the hub; don't
                // let a hub/device ID like "401" in raw reply text trigger the sign-in message.
                err is HubApiException && err.statusCode == 200 -> msg.ifBlank { err::class.java.simpleName }
                err is java.net.SocketTimeoutException -> "the hub didn't answer in time"
                err is java.net.ConnectException || msg.contains("ECONNREFUSED") -> "the hub refused the connection"
                err is java.net.UnknownHostException || err is java.net.NoRouteToHostException ->
                    "the hub isn't reachable on this network"
                msg.contains("401") || msg.contains("Unauthorized", ignoreCase = true) -> "the hub needs a sign-in"
                msg.isBlank() -> err::class.java.simpleName
                else -> msg
            }
        }
    }
}
