package app.melodious.protocol.graph

import app.melodious.protocol.model.ActivityWizardDraft
import app.melodious.protocol.model.ButtonMappingSource
import app.melodious.protocol.model.DeviceCommand
import app.melodious.protocol.model.HaState
import app.melodious.protocol.model.HubActivity
import app.melodious.protocol.model.HubDevice
import app.melodious.protocol.model.HubRole
import app.melodious.protocol.model.HubConfigSnapshot
import app.melodious.protocol.model.RemoteLayout
import app.melodious.protocol.model.ResolvedButtonAction
import app.melodious.protocol.model.SoftButton
import app.melodious.protocol.model.WizardButtonMapping
import app.melodious.protocol.model.WizardRoleDraft
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive

/**
 * Pure Kotlin port of `wizard-model.js` and `activity_graph_repair.mjs`.
 *
 * Enforces all physical universal-remote invariants locally on Android:
 * 1. Disjoint offline ID allocation (`MAP_ID_FLOOR = 52_944_089`, `BUTTON_ID_FLOOR = 1_878_029_713`).
 * 2. Preservation of non-wizard-owned maps (`16420Activity<ID>` Bluetooth HID maps, second surfaces,
 *    RootButtonMap, DeviceButtonMap).
 * 3. Automatic creation/pruning of `16420Activity<ID>` when `KeyboardTextEntryActivityRole` is present.
 * 4. Zero action-less buttons inside any `ActivityButtonMap` (prevents physical remote freeze).
 * 5. Role-based default button derivation (`VolumeActivityRole` -> `ChannelChangingActivityRole` -> Player chain).
 */
object ActivityGraphBuilder {
    const val MAP_ID_FLOOR = 52_944_089
    const val BUTTON_ID_FLOOR = 1_878_029_713
    const val ID_CEILING = 2_147_483_000

    /** Held steps (#248): offered from 0.5 s to 5 s in half-second steps; the engine is blocked for the whole hold. */
    const val HOLD_MIN_MS = 500
    const val HOLD_MAX_MS = 5_000
    const val HOLD_STEP_MS = 500

    /**
     * Can this device command be held? The engine holds IR and Bluetooth sends; a network
     * (transport 64) command ignores the hold, so editors disable it there. Decided from the
     * command's own transport first (a Sony on 65 still has IR commands that hold), then the
     * device's: IP-only when bit 64 is set with no IR or Bluetooth bit (1, 2, 8, 32).
     */
    fun holdSupported(device: HubDevice?, commandName: String): Boolean {
        if (device == null) return false
        val command = device.commands.firstOrNull { it.name == commandName }
        if (command != null) return !command.isNetwork
        val transport = device.transport
        return !(transport > 0 && transport and 64 != 0 && transport and (1 or 2 or 8 or 32) == 0)
    }

    /** One stepper press on a hold time: off to 0.5 s, 0.5 s steps, 5 s cap, below 0.5 s is off again. An off-grid value steps to the next grid point in that direction. */
    fun steppedHold(current: Int?, deltaSteps: Int): Int? {
        val cur = current ?: 0
        val next = when {
            deltaSteps > 0 -> (cur / HOLD_STEP_MS + deltaSteps) * HOLD_STEP_MS
            deltaSteps < 0 && cur > 0 -> ((cur - 1) / HOLD_STEP_MS + deltaSteps + 1) * HOLD_STEP_MS
            else -> cur
        }
        return if (next < HOLD_MIN_MS) null else next.coerceAtMost(HOLD_MAX_MS)
    }

    private val IDENTITY_KEYS = setOf("Id", "Id-", "ButtonId", "ButtonMapId", "ButtonMapId-")

    private val HID_DIRECT_COMMANDS = setOf(
        "Back", "DirectionDown", "DirectionLeft", "DirectionRight", "DirectionUp",
        "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
        "FastForward", "Info", "Menu", "Pause", "Play", "Rewind", "Stop",
        "VolumeDown", "VolumeUp",
    )

    data class RoleTypeSpec(val type: String, val label: String, val hint: String)

    /** Power-only job (#292): turns on/off with the activity, nothing else. Reusable. */
    const val POWER_ONLY_ROLE_TYPE = "PowerOnlyActivityRole"

    val ROLE_TYPES: List<RoleTypeSpec> = listOf(
        RoleTypeSpec("DisplayActivityRole", "Shows the picture", "TV or projector — usually switches to an HDMI input"),
        RoleTypeSpec("VolumeActivityRole", "Controls the volume", "Receiver, soundbar, or TV speakers"),
        RoleTypeSpec("PlayMovieActivityRole", "Plays movies & shows", "Streamer, Blu-ray player, or media box"),
        RoleTypeSpec("PlayGameActivityRole", "Plays games", "Console or gaming PC"),
        RoleTypeSpec("PlayMediaActivityRole", "Plays music & media", "Music streamer or media player"),
        RoleTypeSpec("ChannelChangingActivityRole", "Changes channels", "Cable box, tuner, or set-top box"),
        RoleTypeSpec("KeyboardTextEntryActivityRole", "Keyboard / typing", "Device you type searches and logins into"),
        RoleTypeSpec(POWER_ONLY_ROLE_TYPE, "Also turn on with this activity", "Turns on and off with the activity, nothing else"),
    )

    class IdAllocator(roots: List<JsonElement>) {
        private var nextMapId = MAP_ID_FLOOR + 1
        private var nextEntityId = BUTTON_ID_FLOOR + 1
        private val seen = HashSet<Int>()

        init {
            roots.forEach(::walk)
        }

        private fun walk(element: JsonElement?) {
            when (element) {
                is JsonArray -> element.forEach(::walk)
                is JsonObject -> {
                    for ((key, child) in element) {
                        if (key in IDENTITY_KEYS) {
                            val n = (child as? JsonPrimitive)?.intOrNull ?: child.toString().trim('"').toIntOrNull()
                            if (n != null && n > 0) {
                                seen.add(n)
                                if (key.startsWith("ButtonMapId")) {
                                    if (n + 1 > nextMapId) nextMapId = n + 1
                                } else {
                                    if (n + 1 > nextEntityId) nextEntityId = n + 1
                                }
                            }
                        } else {
                            walk(child)
                        }
                    }
                }
                else -> Unit
            }
        }

        fun allocateMapId(): Int = take(isMap = true)
        fun allocateId(): Int = take(isMap = false)

        private fun take(isMap: Boolean): Int {
            var cursor = if (isMap) nextMapId else nextEntityId
            while (cursor in seen || cursor >= ID_CEILING) {
                cursor += 1
            }
            seen.add(cursor)
            if (isMap) nextMapId = cursor + 1 else nextEntityId = cursor + 1
            return cursor
        }
    }

    /**
     * Parse raw `/api/activity-config` JSON into a rich `HubConfigSnapshot` while retaining
     * the underlying `JsonObject` trees for lossless round-trip saves.
     */
    fun parseConfigSnapshot(root: JsonObject): HubConfigSnapshot {
        val revision = root["revision"]?.jsonPrimitive?.content.orEmpty()
        val activityList = root["activityList"]?.jsonObject ?: JsonObject(emptyMap())
        val mapList = root["mapList"]?.jsonObject ?: JsonObject(emptyMap())
        val functionList = root["functionList"]?.jsonObject ?: JsonObject(emptyMap())
        val deviceList = root["deviceList"]?.jsonObject ?: JsonObject(emptyMap())

        val activities = parseActivities(activityList)
        val devices = parseDevices(deviceList)

        return HubConfigSnapshot(
            revision = revision,
            rawRoot = root,
            activityList = activityList,
            mapList = mapList,
            functionList = functionList,
            deviceList = deviceList,
            activities = activities,
            devices = devices,
            haState = HaState.parseEnvelope(root["haState"] as? JsonObject),
        )
    }

    fun parseActivities(activityList: JsonObject): List<HubActivity> {
        val rawActivities = (activityList["Activities"] as? JsonArray) ?: return emptyList()
        return rawActivities.mapNotNull { el ->
            val obj = el as? JsonObject ?: return@mapNotNull null
            val id = obj["Id-"]?.jsonPrimitive?.content ?: return@mapNotNull null
            val name = obj["Name"]?.jsonPrimitive?.content
                ?: obj["ActivityDisplayName"]?.jsonPrimitive?.content
                ?: "Activity $id"
            val displayName = obj["ActivityDisplayName"]?.jsonPrimitive?.content ?: name
            val type = obj["Type"]?.jsonPrimitive?.intOrNull ?: 1
            val order = obj["ActivityOrder"]?.jsonPrimitive?.intOrNull ?: 0
            val roles = ((obj["Roles"] as? JsonArray) ?: emptyList()).mapNotNull { roleEl ->
                val rObj = roleEl as? JsonObject ?: return@mapNotNull null
                val devId = rObj["DeviceId-"]?.jsonPrimitive?.content ?: return@mapNotNull null
                val roleType = rObj["__type"]?.jsonPrimitive?.content ?: "DisplayActivityRole"
                val selInputObj = rObj["SelectedInput"] as? JsonObject
                val selectedInput = selInputObj?.get("Name")?.jsonPrimitive?.content
                HubRole(
                    id = rObj["Id-"]?.jsonPrimitive?.intOrNull ?: 0,
                    deviceId = devId,
                    roleType = roleType,
                    selectedInput = selectedInput,
                    powerOnOrder = rObj["PowerOnOrder"]?.jsonPrimitive?.intOrNull ?: 1,
                    powerOffOrder = rObj["PowerOffOrder"]?.jsonPrimitive?.intOrNull ?: 1,
                    nextDevicePowerOnDelay = rObj["NextDevicePowerOnDelay"]?.jsonPrimitive?.intOrNull,
                )
            }
            HubActivity(
                id = id,
                name = name,
                displayName = displayName,
                type = type,
                activityOrder = order,
                roles = roles,
                imageKey = (obj["ImageKey"] as? JsonPrimitive)?.takeIf { it.isString }?.content,
            )
        }.sortedBy { it.activityOrder }
    }

    fun parseDevices(deviceList: JsonObject): List<HubDevice> {
        val rawList = (deviceList["DevicesWithFeatures"] as? JsonArray) ?: return emptyList()
        return rawList.mapNotNull { el ->
            val entry = el as? JsonObject ?: return@mapNotNull null
            val dev = (entry["Device"] as? JsonObject) ?: entry
            val id = dev["Id-"]?.jsonPrimitive?.content ?: return@mapNotNull null
            val name = dev["Name"]?.jsonPrimitive?.content
                ?: dev["FriendlyName"]?.jsonPrimitive?.content
                ?: "Device $id"
            val commands = ((entry["Commands"] as? JsonArray) ?: emptyList()).mapNotNull { cmdEl ->
                val cObj = cmdEl as? JsonObject ?: return@mapNotNull null
                val cName = cObj["Name"]?.jsonPrimitive?.content ?: return@mapNotNull null
                DeviceCommand(
                    name = cName,
                    functionId = cObj["FunctionId-"]?.jsonPrimitive?.intOrNull ?: 0,
                    keyCode = cObj["KeyCode"]?.jsonPrimitive?.content.orEmpty(),
                    transportType = (cObj["TransportType"] as? JsonPrimitive)?.intOrNull ?: 1,
                )
            }
            // Real input names ("HDMI 2") and the command that selects each live in DeviceFeatures.
            // Activities store those names in SelectedInput, so the editor and Fix it must use them too.
            val featureInputs = parseFeatureInputs(entry)
            val inputCommands = featureInputs.associate { it.first to it.second }
            val inputs = featureInputs.map { it.first }.ifEmpty {
                commands
                    .map { it.name }
                    .filter { it.startsWith("Input", ignoreCase = true) }
                    .map { it.removePrefix("Input").removePrefix("input").ifBlank { it } }
                    .distinct()
            }
            HubDevice(
                id = id,
                name = name,
                manufacturer = dev["Manufacturer"]?.jsonPrimitive?.content.orEmpty(),
                model = dev["Model"]?.jsonPrimitive?.content.orEmpty(),
                type = (dev["DeviceTypeDisplayName"] ?: dev["DeviceType"])?.jsonPrimitive?.content.orEmpty(),
                transport = dev["Transport"]?.jsonPrimitive?.intOrNull ?: 1,
                btAddress = dev["BTAddress"]?.jsonPrimitive?.content.orEmpty(),
                isKeyboardAssociated = dev["IsKeyboardAssociated"]?.jsonPrimitive?.booleanOrNull ?: false,
                commands = commands,
                inputs = inputs,
                inputCommands = inputCommands,
                haKey = deviceToken(dev, "{d}"),
                autoDetectedId = (dev["AutoDetectedDevice"] as? JsonObject)?.get("Id")
                    ?.let { (it as? JsonPrimitive)?.contentOrNull }.orEmpty(),
            )
        }
    }

    /** One `Device.Tokens.Parameters` value by key, trimmed; null when absent or blank. */
    private fun deviceToken(dev: JsonObject, key: String): String? =
        ((dev["Tokens"] as? JsonObject)?.get("Parameters") as? JsonArray).orEmpty()
            .mapNotNull { it as? JsonObject }
            .firstOrNull { (it["Key"] as? JsonPrimitive)?.contentOrNull == key }
            ?.let { (it["Value"] as? JsonPrimitive)?.contentOrNull?.trim() }
            ?.takeIf { it.isNotEmpty() }

    /** `(InputName, IRCommandName)` pairs from `DeviceFeatures[].Inputs[]`, in `InputOrder`. */
    private fun parseFeatureInputs(entry: JsonObject): List<Pair<String, String>> {
        val features = (entry["DeviceFeatures"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }
        return features.flatMap { feature ->
            (feature["Inputs"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }
        }.sortedBy { it["InputOrder"]?.jsonPrimitive?.intOrNull ?: Int.MAX_VALUE }
            .mapNotNull { input ->
                val name = input["InputName"]?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() } ?: return@mapNotNull null
                val command = (input["Actions"] as? JsonArray).orEmpty()
                    .mapNotNull { (it as? JsonObject)?.get("IRCommandName")?.jsonPrimitive?.contentOrNull }
                    .firstOrNull().orEmpty()
                name to command
            }
            .distinctBy { it.first }
    }

    /**
     * Resolve the activity map a setup/editor draft should read, as the wizard
     * does: the activity's own 16414 map, falling back to 16417 hard keys
     * (mapped DVR→Dvr) only when 16414 is missing. Touch-only and keyboard
     * keys never leak into 16414. Double-press is carried through (P06 #3).
     */
    fun resolveActivityButtons(
        snapshot: HubConfigSnapshot,
        activityId: String,
    ): Map<String, ResolvedButtonAction> = resolveButtons(snapshot, activityId, forRemote = false)

    /**
     * Every sequence an activity's maps carry, for pickers (#369): the
     * wizard's own 16414 map first, then the other remotes' maps for the
     * same activity, deduplicated by SequenceId. Sequences live per map;
     * a writer copies the chosen one into the map it writes.
     */
    fun activitySequences(snapshot: HubConfigSnapshot, activityId: String): List<SequenceDraft> {
        val buttonMaps = (snapshot.mapList["ButtonMaps"] as? JsonArray) ?: return emptyList()
        val activityMaps = buttonMaps.mapNotNull { it as? JsonObject }
            .filter { it["ActivityId-"]?.jsonPrimitive?.content == activityId }
        val order = listOf("16414", "16417", "16422", "16423")
        val ordered = order.mapNotNull { prefix ->
            activityMaps.firstOrNull { it.text("ButtonMapIdentifier") == "${prefix}Activity$activityId" }
        } + activityMaps.filter { m -> order.none { m.text("ButtonMapIdentifier")?.startsWith(it) == true } }
        val seen = HashSet<Int>()
        val out = mutableListOf<SequenceDraft>()
        for (map in ordered) {
            for (seq in (map["Sequences"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }) {
                val id = seq["SequenceId"]?.jsonPrimitive?.intOrNull ?: continue
                if (!seen.add(id)) continue
                out.add(
                    SequenceDraft(
                        key = id.toString(),
                        name = seq.text("Name").orEmpty().ifBlank { "Sequence" },
                        steps = TouchScreenGraph.parseSteps(seq["Actions"]),
                        sequenceId = id,
                    )
                )
            }
        }
        return out
    }

    /** The steps of one sequence in one of an activity's maps, or null. */
    fun sequenceSteps(snapshot: HubConfigSnapshot, activityId: String?, sequenceId: Int): List<SequenceStep>? {
        val buttonMaps = (snapshot.mapList["ButtonMaps"] as? JsonArray) ?: return null
        val maps = buttonMaps.mapNotNull { it as? JsonObject }
            .filter { activityId == null || it["ActivityId-"]?.jsonPrimitive?.content == activityId }
        for (map in maps) {
            val seq = (map["Sequences"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }
                .firstOrNull { it["SequenceId"]?.jsonPrimitive?.intOrNull == sequenceId }
                ?: continue
            return TouchScreenGraph.parseSteps(seq["Actions"])
        }
        return null
    }

    private fun sequenceContentKey(seq: JsonObject): String =
        JsonObject(seq.toMutableMap().apply { put("SequenceId", JsonNull) }).toString()

    private fun sequencesOf(map: JsonObject): List<JsonObject> =
        (map["Sequences"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }

    /**
     * Put `source` into `target` sequences so a ButtonSequenceAction resolves
     * in that map. Keeps the SequenceId unless it is taken there by a
     * different sequence, then allocates a fresh one. Returns the id used.
     */
    private fun ensureSequenceIn(target: MutableList<JsonObject>, source: JsonObject, alloc: IdAllocator, allMaps: List<JsonObject>): Int {
        val sourceId = source["SequenceId"]?.jsonPrimitive?.intOrNull ?: return -1
        val own = target.firstOrNull { it["SequenceId"]?.jsonPrimitive?.intOrNull == sourceId }
        if (own != null && sequenceContentKey(own) == sequenceContentKey(source)) return sourceId
        val takenElsewhere = allMaps.any { m ->
            sequencesOf(m).any {
                it["SequenceId"]?.jsonPrimitive?.intOrNull == sourceId &&
                    sequenceContentKey(it) != sequenceContentKey(source)
            }
        }
        var id = sourceId
        if (own != null || takenElsewhere) {
            val used = HashSet<Int>()
            allMaps.forEach { m -> sequencesOf(m).forEach { used.add(it["SequenceId"]?.jsonPrimitive?.intOrNull ?: -1) } }
            target.forEach { used.add(it["SequenceId"]?.jsonPrimitive?.intOrNull ?: -1) }
            id = generateSequence { alloc.allocateId() }.first { it !in used }
        }
        target.add(JsonObject(source.toMutableMap().apply { put("SequenceId", JsonPrimitive(id)) }))
        return id
    }

    private fun findSequenceSource(maps: List<JsonObject>, activityId: Int, sequenceId: Int): JsonObject? {
        val same = maps.filter { it["ActivityId-"]?.jsonPrimitive?.content == activityId.toString() }
        for (map in same + maps) {
            sequencesOf(map).firstOrNull { it["SequenceId"]?.jsonPrimitive?.intOrNull == sequenceId }?.let { return it }
        }
        return null
    }

    private fun sequenceActionJson(sequenceId: Int, eventType: Int): JsonObject = JsonObject(
        mapOf(
            "__type" to JsonPrimitive("ButtonSequenceAction"),
            "SequenceId" to JsonPrimitive(sequenceId),
            "Order" to JsonPrimitive(0),
            "EventType" to JsonPrimitive(eventType),
            "Id" to JsonPrimitive(0),
        )
    )

    /**
     * Every key the activity remote shows, mirroring `activityKeys` in
     * remote-model.js: all activity maps with the own 16414 map first, then
     * the Touch and Companion maps. Number keys come from those maps or from
     * the Touch's on-screen number pad (FunctionGroupType 2 / untyped), but
     * ordinary FGT0 digit buttons stay in the "This activity" row.
     */
    fun resolveActivityRemoteKeyMap(
        snapshot: HubConfigSnapshot,
        activityId: String,
    ): Map<String, ResolvedButtonAction> {
        val out = LinkedHashMap(resolveButtons(snapshot, activityId, forRemote = true))
        for (button in resolveActivitySoftButtons(snapshot, activityId)) {
            val digit = button.digit ?: continue
            val key = "Number$digit"
            if (key in out) continue
            out[key] = ResolvedButtonAction(
                buttonKey = key,
                buttonLabel = button.label,
                pressDeviceId = button.deviceId,
                pressDeviceName = button.deviceName,
                pressCommand = button.command,
                pressFunctionId = button.functionId,
            )
        }
        fillMissingNavigation(out, snapshot, activityId)
        return out
    }

    /**
     * Navigation keys the activity maps never set (#461): a Bluetooth streamer
     * activity can carry no resolvable Direction/Select hard keys at all,
     * which left the activity remote's D-pad and touchpad dead while the same
     * device page worked (it matches the device's own commands by alias).
     * Fill only those keys, from the activity's control device by
     * [preferredDeviceForButtonKey]'s role chain and the device page's alias
     * matching; keys the maps set are untouched.
     */
    private fun fillMissingNavigation(
        out: MutableMap<String, ResolvedButtonAction>,
        snapshot: HubConfigSnapshot,
        activityId: String,
    ) {
        if (NAV_FALLBACK_KEYS.all { it in out }) return
        val activity = snapshot.activities.firstOrNull { it.id == activityId } ?: return
        if (activity.roles.isEmpty()) return
        val devicesById = snapshot.devices.associateBy { it.id }
        val orderedIds = NAV_ROLE_CHAIN.flatMap { roleType ->
            activity.roles.filter { it.roleType.contains(roleType) }.map { it.deviceId }
        }.distinct()
        for (key in NAV_FALLBACK_KEYS) {
            if (key in out) continue
            val hotspot = RemoteLayout.REMOTE_BUTTONS.firstOrNull { it.canonicalButtonKey == key } ?: continue
            for (deviceId in orderedIds) {
                val device = devicesById[deviceId] ?: continue
                val command = RemoteLayout.matchCommand(device.commands, hotspot.aliases) ?: continue
                out[key] = ResolvedButtonAction(
                    buttonKey = key,
                    buttonLabel = RemoteLayout.LABEL_BY_BUTTON_KEY[key] ?: key,
                    pressDeviceId = device.id,
                    pressDeviceName = device.name,
                    pressCommand = command.name,
                    pressFunctionId = command.functionId,
                )
                break
            }
        }
    }

    private val NAV_FALLBACK_KEYS = listOf("DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select")

    private val NAV_ROLE_CHAIN = listOf(
        "PlayGameActivityRole",
        "PlayMovieActivityRole",
        "PlayMediaActivityRole",
        "ChannelChangingActivityRole",
        "KeyboardTextEntryActivityRole",
        "DisplayActivityRole",
    )

    /** Canonical firmware ButtonKey for a map's key name, or null for keys the remote has no key for. */
    private fun canonicalRemoteKey(rawKey: String): String? {
        if (rawKey.isEmpty()) return null
        if (rawKey == "Dash") return "NumberPlus"
        if (rawKey == "Enter") return "NumberEnter"
        val lower = rawKey.lowercase()
        // The Touch and HID maps also spell keys by label ("Up", "OK", ...);
        // the device page matches those names, so resolve them too (#461).
        return RemoteLayout.BUTTON_KEY_BY_LABEL.values.firstOrNull { it.lowercase() == lower }
            ?: RemoteLayout.BUTTON_KEY_BY_LABEL.entries.firstOrNull { it.key.lowercase() == lower }?.value
    }

    private fun resolveButtons(
        snapshot: HubConfigSnapshot,
        activityId: String,
        forRemote: Boolean,
    ): Map<String, ResolvedButtonAction> {
        val devicesById = snapshot.devices.associateBy { it.id }
        val buttonMaps = (snapshot.mapList["ButtonMaps"] as? JsonArray) ?: return emptyMap()
        val activityMaps = buttonMaps.mapNotNull { it as? JsonObject }.filter {
            it["ActivityId-"]?.jsonPrimitive?.content == activityId &&
                it["__type"]?.jsonPrimitive?.content == "ActivityButtonMap"
        }
        val wizardMap = activityMaps.firstOrNull { isWizardOwnedActivityMap(it, activityId) }
        val sourceMaps: List<JsonObject> = when {
            forRemote -> if (wizardMap != null) listOf(wizardMap) + activityMaps.filter { it !== wizardMap } else activityMaps
            wizardMap != null -> listOf(wizardMap)
            else -> activityMaps.filter {
                it["ButtonMapIdentifier"]?.jsonPrimitive?.content == TouchScreenGraph.identifier(activityId)
            }
        }
        fun canonicalKeyFor(map: JsonObject, rawKey: String): String? {
            if (forRemote) return canonicalRemoteKey(rawKey)
            val id = map["ButtonMapIdentifier"]?.jsonPrimitive?.content.orEmpty()
            // Touch spells Dvr as DVR; file under the wizard's Dvr name.
            if (id.startsWith("16417Activity") && rawKey == "DVR") return "Dvr"
            return rawKey
        }
        val out = LinkedHashMap<String, ResolvedButtonAction>()
        for (map in sourceMaps) {
            val buttons = (map["Buttons"] as? JsonArray) ?: continue
            val isTouch = map["ButtonMapIdentifier"]?.jsonPrimitive?.content.orEmpty().startsWith("16417Activity")
            for (btnEl in buttons) {
                val btn = btnEl as? JsonObject ?: continue
                if (btn["__type"]?.jsonPrimitive?.content != "HardRemoteButton") continue
                val rawKey = btn["ButtonKey"]?.jsonPrimitive?.content ?: continue
                if (forRemote) {
                    // The Touch has no hard number keys; only its own keys apply.
                    // Label spellings ("Up", "OK") canonicalize into the set (#461).
                    if (isTouch && rawKey !in TOUCH_HARD_KEYS && canonicalRemoteKey(rawKey) !in TOUCH_HARD_KEYS) continue
                } else {
                    // Touch has no number keys; never draft them into 16414.
                    if (map !== wizardMap && rawKey !in TOUCH_HARD_KEYS) continue
                }
                val key = canonicalKeyFor(map, rawKey) ?: continue
                if (key in out) continue
                val pressAction = btn["ButtonAction"] as? JsonObject
                // #369: a press can run a sequence instead of one command.
                val pressType = pressAction?.text("__type").orEmpty()
                val pressSeqId = if (pressType.contains("ButtonSequenceAction")) {
                    pressAction?.get("SequenceId")?.jsonPrimitive?.intOrNull
                } else null
                val pressDevId = if (pressSeqId != null) "" else pressAction?.get("DeviceId-")?.jsonPrimitive?.content.orEmpty()
                val pressCmd = if (pressSeqId != null) "" else pressAction?.get("CommandName")?.jsonPrimitive?.content.orEmpty()
                val pressFnId = pressAction?.get("FunctionId-")?.jsonPrimitive?.intOrNull ?: 0
                val pressSeqName = pressSeqId?.let { seqId ->
                    ((map["Sequences"] as? JsonArray).orEmpty()).mapNotNull { it as? JsonObject }
                        .firstOrNull { it["SequenceId"]?.jsonPrimitive?.intOrNull == seqId }?.text("Name")
                }

                val holdAction = btn["ButtonLongPressAction"] as? JsonObject
                val holdType = holdAction?.text("__type").orEmpty()
                val holdSeqId = if (holdType.contains("ButtonSequenceAction")) {
                    holdAction?.get("SequenceId")?.jsonPrimitive?.intOrNull
                } else null
                val holdSeqName = holdSeqId?.let { seqId ->
                    ((map["Sequences"] as? JsonArray).orEmpty()).mapNotNull { it as? JsonObject }
                        .firstOrNull { it["SequenceId"]?.jsonPrimitive?.intOrNull == seqId }?.text("Name")
                }
                val holdDevId = if (holdSeqId != null) null else holdAction?.get("DeviceId-")?.jsonPrimitive?.content
                val holdCmd = if (holdSeqId != null) null else holdAction?.get("CommandName")?.jsonPrimitive?.content
                val holdFnId = holdAction?.get("FunctionId-")?.jsonPrimitive?.intOrNull ?: 0

                val doubleAction = btn["ButtonDoublePressAction"] as? JsonObject
                val doubleDevId = doubleAction?.get("DeviceId-")?.jsonPrimitive?.content
                val doubleCmd = doubleAction?.get("CommandName")?.jsonPrimitive?.content
                val doubleFnId = doubleAction?.get("FunctionId-")?.jsonPrimitive?.intOrNull ?: 0

                // #542: the remote view lights a key with any action. A key
                // whose press is missing (or sends nothing) but whose hold or
                // double press does something is assigned there; a wizard
                // draft still needs a press, so it keeps skipping such keys.
                val hasPress = pressSeqId != null || (pressDevId.isNotBlank() && pressCmd.isNotBlank())
                val hasHold = holdSeqId != null || (!holdDevId.isNullOrBlank() && !holdCmd.isNullOrBlank())
                val hasDouble = !doubleDevId.isNullOrBlank() && !doubleCmd.isNullOrBlank()
                if (!hasPress && !(forRemote && (hasHold || hasDouble))) continue

                out[key] = ResolvedButtonAction(
                    buttonKey = key,
                    buttonLabel = RemoteLayout.LABEL_BY_BUTTON_KEY[key] ?: key,
                    pressDeviceId = pressDevId,
                    pressDeviceName = if (pressDevId.isBlank()) "" else devicesById[pressDevId]?.name ?: "Device $pressDevId",
                    pressCommand = pressCmd,
                    pressFunctionId = pressFnId,
                    holdDeviceId = holdDevId,
                    holdDeviceName = holdDevId?.let { devicesById[it]?.name ?: "Device $it" },
                    holdCommand = holdCmd,
                    holdFunctionId = holdFnId,
                    doublePressDeviceId = doubleDevId,
                    doublePressDeviceName = doubleDevId?.let { devicesById[it]?.name ?: "Device $it" },
                    doublePressCommand = doubleCmd,
                    doublePressFunctionId = doubleFnId,
                    pressSequenceId = pressSeqId,
                    pressSequenceName = pressSeqName,
                    holdSequenceId = holdSeqId,
                    holdSequenceName = holdSeqName,
                )
            }
        }
        return out
    }

    /**
     * On-screen buttons for an activity, in menu order. Only command buttons are returned; client
     * actions (the screen's own "123" numpad toggle) have no meaning outside a Harmony touch screen.
     */
    fun resolveActivitySoftButtons(snapshot: HubConfigSnapshot, activityId: String): List<SoftButton> {
        val devicesById = snapshot.devices.associateBy { it.id }
        val buttonMaps = (snapshot.mapList["ButtonMaps"] as? JsonArray) ?: return emptyList()
        val touchMaps = buttonMaps.mapNotNull { it as? JsonObject }
            .filter {
                it["ActivityId-"]?.jsonPrimitive?.content == activityId &&
                    it["ButtonMapIdentifier"]?.jsonPrimitive?.contentOrNull?.startsWith("16417") == true
            }
        val sequences = touchMaps.flatMap { (it["Sequences"] as? JsonArray).orEmpty() }
            .mapNotNull { it as? JsonObject }
            .associate { (it["SequenceId"]?.jsonPrimitive?.contentOrNull ?: "") to it }
        return touchMaps
            .flatMap { (it["Buttons"] as? JsonArray).orEmpty() }
            .mapNotNull { el ->
                val btn = el as? JsonObject ?: return@mapNotNull null
                if (btn["__type"]?.jsonPrimitive?.contentOrNull != "SoftRemoteButton") return@mapNotNull null
                val action = btn["ButtonAction"] as? JsonObject ?: return@mapNotNull null
                val order = (btn["MenuItem"] as? JsonObject)?.get("IndexInMenu")?.jsonPrimitive?.intOrNull ?: Int.MAX_VALUE
                if (action["__type"]?.jsonPrimitive?.contentOrNull == "ButtonSequenceAction") {
                    val seq = sequences[action["SequenceId"]?.jsonPrimitive?.contentOrNull] ?: return@mapNotNull null
                    val steps = TouchScreenGraph.parseSteps(seq["Actions"]).takeIf { it.isNotEmpty() } ?: return@mapNotNull null
                    return@mapNotNull SoftButton(
                        label = btn["TextOnRemote"]?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() }
                            ?: seq["Name"]?.jsonPrimitive?.contentOrNull ?: "Sequence",
                        deviceId = "", deviceName = "", command = "",
                        order = order,
                        steps = steps,
                    )
                }
                if (action["__type"]?.jsonPrimitive?.contentOrNull != "ButtonCommandAction") return@mapNotNull null
                val deviceId = action["DeviceId-"]?.jsonPrimitive?.contentOrNull ?: return@mapNotNull null
                val command = action["CommandName"]?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() } ?: return@mapNotNull null
                val label = btn["TextOnRemote"]?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() } ?: command
                val fgt = (btn["FunctionGroupType"] as? JsonPrimitive)?.intOrNull
                val holdAction = btn["ButtonLongPressAction"] as? JsonObject
                val holdDevId = holdAction?.get("DeviceId-")?.jsonPrimitive?.contentOrNull
                val holdCmd = holdAction?.get("CommandName")?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() }
                val holdFnId = holdAction?.get("FunctionId-")?.jsonPrimitive?.intOrNull ?: 0
                SoftButton(
                    label = humanizeLabel(label),
                    deviceId = deviceId,
                    deviceName = devicesById[deviceId]?.name ?: "Device $deviceId",
                    command = command,
                    functionId = action["FunctionId-"]?.jsonPrimitive?.intOrNull ?: 0,
                    order = (btn["MenuItem"] as? JsonObject)?.get("IndexInMenu")?.jsonPrimitive?.intOrNull ?: Int.MAX_VALUE,
                    functionGroupType = fgt,
                    holdDeviceId = holdDevId,
                    holdCommand = holdCmd,
                    holdFunctionId = holdFnId,
                )
            }
            .distinctBy {
                if (it.steps.isNotEmpty()) "seq:${it.label}:${it.order}"
                else if (it.digit != null) "pad:${it.deviceId}:${it.command}"
                else "soft:${it.deviceId}:${it.command}:${it.holdDeviceId.orEmpty()}:${it.holdCommand.orEmpty()}"
            }
            .sortedBy { it.order }
    }

    /** "PreviousTrack" -> "Previous Track"; labels people typed themselves are left alone. */
    fun humanizeLabel(raw: String): String =
        if (raw.contains(' ')) raw else raw.replace(Regex("(?<=[a-z])(?=[A-Z])"), " ")

    /**
     * Same priority chain as `wizard-model.js` `preferredDeviceForButtonKey`.
     * Power-only (#292) is intentionally absent: it never supplies button suggestions.
     */
    fun preferredDeviceForButtonKey(buttonKey: String, roles: List<WizardRoleDraft>): String {
        val identity = buttonKey.lowercase()
        if (identity.isEmpty()) return ""
        fun roleDeviceId(roleTypeSubstring: String): String =
            roles.firstOrNull { it.deviceId.isNotBlank() && it.roleType.contains(roleTypeSubstring) }?.deviceId.orEmpty()

        if (identity in setOf("volumeup", "volumedown", "volumemute", "mute")) {
            return roleDeviceId("VolumeActivityRole")
        }
        if (identity == "channelup" || identity == "channeldown" || identity.matches(Regex("^(number[0-9]|[0-9])$"))) {
            val ch = roleDeviceId("ChannelChangingActivityRole")
            if (ch.isNotEmpty()) return ch
        }
        return sequenceOf(
            "PlayGameActivityRole",
            "PlayMovieActivityRole",
            "PlayMediaActivityRole",
            "ChannelChangingActivityRole",
            "KeyboardTextEntryActivityRole",
            "DisplayActivityRole",
        ).map(::roleDeviceId).firstOrNull { it.isNotEmpty() }.orEmpty()
    }

    /** Assignable remote keys grouped the way people think about a remote. PrevChannel is the
     *  remote's Back key; NumberPlus and NumberEnter are the "--" and "E" keys either side of 0. */
    val BUTTON_GROUPS: List<Pair<String, List<String>>> = listOf(
        "Volume & channel" to listOf("VolumeUp", "VolumeDown", "VolumeMute", "ChannelUp", "ChannelDown"),
        "Navigation" to listOf("DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select", "PrevChannel", "Menu", "Exit", "Guide", "Info", "Dvr"),
        "Playback" to listOf("Play", "Pause", "Rewind", "FastForward", "Stop", "Record"),
        "Colour keys" to listOf("Red", "Green", "Yellow", "Blue"),
        "Numbers" to listOf("Number1", "Number2", "Number3", "Number4", "Number5", "Number6", "Number7", "Number8", "Number9", "NumberPlus", "Number0", "NumberEnter"),
    )

    /** Keys the wizard never fills in by itself: what "--" and "E" should send differs by
     *  device, and their aliases also match OK's and the volume keys' commands. */
    private val NO_DEFAULT_KEYS = setOf("NumberPlus", "NumberEnter")

    /**
     * Pure derivation: every assignable wizard key -> mapping when the preferred
     * role device actually has a matching command.
     */
    fun deriveDefaultButtons(
        roles: List<WizardRoleDraft>,
        devices: List<HubDevice>,
    ): Map<String, WizardButtonMapping> {
        val byId = devices.associateBy { it.id }
        val out = LinkedHashMap<String, WizardButtonMapping>()
        for (button in RemoteLayout.REMOTE_BUTTONS) {
            val buttonKey = button.canonicalButtonKey ?: continue
            if (buttonKey in NO_DEFAULT_KEYS) continue
            val deviceId = preferredDeviceForButtonKey(buttonKey, roles)
            if (deviceId.isEmpty()) continue
            val device = byId[deviceId] ?: continue
            val command = RemoteLayout.matchCommand(device.commands, button.aliases) ?: continue
            if (command.name.isBlank()) continue
            out[buttonKey] = WizardButtonMapping(
                deviceId = deviceId,
                commandName = command.name,
                functionId = command.functionId,
                source = ButtonMappingSource.DEFAULT,
            )
        }
        return out
    }

    /**
     * Hardware-proven one-shot commands (P11): toggles double-fire when held
     * >=300ms, so they need self-long (long == short, EventType 2).
     */
    private val ONE_SHOT_COMMANDS = setOf(
        "powertoggle", "playpause", "mute", "skipforward", "skipback", "run", "activate", "press",
    )

    fun isOneShotCommand(commandName: String?): Boolean {
        if (commandName.isNullOrBlank()) return false
        val key = commandName.lowercase().replace(Regex("[^a-z0-9]"), "")
        return key in ONE_SHOT_COMMANDS
    }

    fun recommendedPressMode(commandName: String?): String =
        if (isOneShotCommand(commandName)) "oneShot" else "standard"

    /**
     * Reconcile `draft.buttons` after role/device changes (P06 #7 / P13):
     * - Keeps non-member "Extra controls" (any device in DeviceList works on
     *   hard keys), flagged `extra=true` for the UI badge.
     * - Drops only mappings whose device vanished from the hub.
     * - Never overwrites `USER` or `EXISTING` mappings.
     * - Fills empty keys from `deriveDefaultButtons` only when `fillDefaults`
     *   is true. The wizard passes false when opening an existing activity,
     *   so unmapped keys stay unmapped until Reset.
     */
    fun reconcileWizardButtons(
        buttons: Map<String, WizardButtonMapping>,
        roles: List<WizardRoleDraft>,
        devices: List<HubDevice>,
        fillDefaults: Boolean = true,
    ): Map<String, WizardButtonMapping> {
        val roleDeviceIds = roles.map { it.deviceId }.filter { it.isNotBlank() }.toSet()
        val deviceIds = devices.map { it.id }.filter { it.isNotBlank() }.toSet()
        val defaults = if (fillDefaults) deriveDefaultButtons(roles, devices) else emptyMap()
        val next = LinkedHashMap<String, WizardButtonMapping>()

        for ((key, mapping) in buttons) {
            val isSequence = mapping.pressSequenceId != null
            if (mapping.commandName.isBlank() && !isSequence) continue
            if (!isSequence && deviceIds.isNotEmpty() && mapping.deviceId !in deviceIds) continue
            if (mapping.source == ButtonMappingSource.USER || mapping.source == ButtonMappingSource.EXISTING) {
                val extra = !isSequence && mapping.deviceId !in roleDeviceIds
                next[key] = mapping.copy(extra = extra)
            }
        }
        for ((key, def) in defaults) {
            if (key !in next) {
                next[key] = def
            }
        }
        return next
    }

    fun wizardMapIdentifier(activityId: String): String = "16414Activity$activityId"
    fun hidMapIdentifier(activityId: String): String = "16420Activity$activityId"

    fun isWizardOwnedActivityMap(map: JsonObject, activityId: String): Boolean =
        map["ButtonMapIdentifier"]?.jsonPrimitive?.content == wizardMapIdentifier(activityId)

    fun isKeyboardHidActivityMap(map: JsonObject): Boolean =
        map["ButtonMapIdentifier"]?.jsonPrimitive?.content?.matches(Regex("^16420Activity-?\\d+$")) == true

    /**
     * The Harmony Touch's hard keys, as Logitech's own 16417Activity maps name them. The Touch has
     * no hard number keys (its number pad is on screen) and spells the 16414 surface's "Dvr" as "DVR".
     */
    private val TOUCH_HARD_KEYS = setOf(
        "Blue", "ChannelDown", "ChannelUp", "DVR", "DirectionDown", "DirectionLeft",
        "DirectionRight", "DirectionUp", "Exit", "FastForward", "Green", "Guide",
        "Info", "Menu", "Pause", "Play", "PrevChannel", "Record", "Red", "Rewind",
        "Select", "Stop", "VolumeDown", "VolumeMute", "VolumeUp", "Yellow",
    )

    /** The Touch's name for a wizard key, or "" when the Touch has no such key. */
    fun touchHardKey(buttonKey: String): String {
        val key = if (buttonKey == "Dvr") "DVR" else buttonKey
        return if (key in TOUCH_HARD_KEYS) key else ""
    }

    private fun JsonObject.text(key: String): String? = (this[key] as? JsonPrimitive)?.contentOrNull

    private fun actionShape(action: JsonElement?): List<String?>? =
        (action as? JsonObject)?.let { obj -> listOf("__type", "DeviceId-", "CommandName", "ActivityId-", "SequenceId").map { obj.text(it) } }

    private fun sameButton(left: JsonObject?, right: JsonObject?): Boolean {
        if (left == null || right == null) return left == null && right == null
        return listOf("ButtonAction", "ButtonLongPressAction", "ButtonDoublePressAction")
            .all { actionShape(left[it]) == actionShape(right[it]) }
    }

    private fun hardButtonsByTouchKey(map: JsonObject?): Map<String, JsonObject> {
        val out = LinkedHashMap<String, JsonObject>()
        for (button in (map?.get("Buttons") as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }) {
            if (button.text("__type") != "HardRemoteButton") continue
            val key = touchHardKey(button.text("ButtonKey").orEmpty())
            if (key.isNotEmpty() && key !in out) out[key] = button
        }
        return out
    }

    private fun hasSurface(map: JsonObject): Boolean =
        listOf("SurfaceId-", "SurfaceId", "ButtonMapSurfaceId-", "ButtonMapSurfaceId")
            .any { map[it] != null && map[it] !is JsonNull }

    private fun surfaceTemplate(maps: List<JsonObject>, prefix: String = "16414"): JsonObject? {
        fun id(m: JsonObject): String = m.text("ButtonMapIdentifier").orEmpty()
        fun pick(predicate: (JsonObject) -> Boolean): JsonObject? = maps.firstOrNull { hasSurface(it) && predicate(it) }
        val own = if (prefix.isNotEmpty()) {
            pick { it.text("__type") == "ActivityButtonMap" && id(it).startsWith("${prefix}Activity") }
                ?: pick { id(it) == "${prefix}Root" }
                ?: pick { id(it).startsWith(prefix) }
        } else null
        // A screen remote (16417) never borrows Smart Control/Companion surface ids:
        // if no 16417 map carries them, they stay null on every activity map built for it.
        if (own != null || prefix == "16417") return own
        return pick { it.text("__type") == "ActivityButtonMap" }
            ?: pick { id(it).endsWith("Root") }
            ?: pick { true }
            ?: maps.firstOrNull { it.text("__type") == "ActivityButtonMap" && id(it).startsWith("${prefix}Activity") }
            ?: maps.firstOrNull { it.text("__type") == "ActivityButtonMap" }
    }

    /**
     * The Touch answers its hard buttons from its own 16417Activity map, never the 16414 one;
     * Logitech's maps carry the same hard buttons on both. Mirrors wizard-model.js
     * mirrorTouchHardButtons: a Touch map with no hard buttons gets every one the wizard map has;
     * one that already has some keeps them and takes only the keys this edit changed, so a
     * Touch-only mapping set up in MyHarmony survives. Buttons that aren't hard buttons are
     * untouched. A hub with a Touch surface or a paired 16417 screen remote (for example an
     * offline hub with no cloud 16417 maps yet, #219/#226) gets one; without a 16417 sibling its
     * surface ids stay null rather than borrowing the Smart Control's.
     */
    fun mirrorTouchHardButtons(
        maps: List<JsonObject>,
        activityId: Int,
        wizardMap: JsonObject,
        previousWizardMap: JsonObject?,
        alloc: IdAllocator,
        now: String,
        remotes: Collection<String> = emptyList(),
    ): List<JsonObject> {
        val identifier = TouchScreenGraph.identifier(activityId.toString())
        val result = maps.toMutableList()
        var index = result.indexOfFirst { it.text("ButtonMapIdentifier") == identifier }
        if (index < 0) {
            val own = maps.firstOrNull { it.text("ButtonMapIdentifier")?.startsWith("16417Activity") == true }
                ?: maps.firstOrNull { it.text("ButtonMapIdentifier")?.startsWith("16417") == true }
            if (own == null && "16417" !in remotes) return maps
            val surf = if (own != null) surfaceTemplate(maps, "16417") ?: own else null
            fun surfField(key: String): JsonElement =
                own?.get(key)?.takeIf { it !is JsonNull } ?: surf?.get(key)?.takeIf { it !is JsonNull } ?: JsonNull
            result.add(
                JsonObject(
                    mapOf(
                        "ButtonMapId-" to JsonPrimitive(alloc.allocateMapId()),
                        "ActivityId-" to JsonPrimitive(activityId),
                        "Buttons" to JsonArray(emptyList()),
                        "ButtonMapSurfaceId-" to surfField("ButtonMapSurfaceId-"),
                        "__type" to JsonPrimitive("ActivityButtonMap"),
                        "RemoteId-" to surfField("RemoteId-"),
                        "ButtonMapIdentifier" to JsonPrimitive(identifier),
                        "DateModified" to JsonPrimitive(now),
                        "Sequences" to JsonArray(emptyList()),
                        "SurfaceId-" to surfField("SurfaceId-"),
                    )
                )
            )
            index = result.size - 1
        }
        val touch = result[index]
        val next = hardButtonsByTouchKey(wizardMap)
        val before = hardButtonsByTouchKey(previousWizardMap)
        val current = hardButtonsByTouchKey(touch)
        val mirrorAll = current.isEmpty()
        val touchSequences = sequencesOf(touch).toMutableList()
        val changes = LinkedHashMap<String, JsonObject?>() // null drops the key
        for (key in next.keys + current.keys) {
            val wanted = next[key]
            if (!mirrorAll && sameButton(wanted, before[key])) continue
            if (wanted == null) {
                changes[key] = null
                continue
            }
            if (current[key] != null && sameButton(wanted, current[key])) continue
            val copied = wanted.toMutableMap().apply {
                put("ButtonId", current[key]?.get("ButtonId") ?: JsonPrimitive(alloc.allocateId()))
                put("FunctionGroupType", JsonPrimitive(0))
                put("ButtonKey", JsonPrimitive(key))
            }
            // A sequence press/hold takes its sequence into the Touch map (#369).
            for (field in listOf("ButtonAction", "ButtonLongPressAction", "ButtonDoublePressAction")) {
                val action = copied[field] as? JsonObject ?: continue
                if (action.text("__type")?.contains("ButtonSequenceAction") != true) continue
                val seqId = action["SequenceId"]?.jsonPrimitive?.intOrNull ?: continue
                val source = sequencesOf(wizardMap).firstOrNull { it["SequenceId"]?.jsonPrimitive?.intOrNull == seqId } ?: continue
                val resolvedId = ensureSequenceIn(touchSequences, source, alloc, result + wizardMap)
                copied[field] = JsonObject(action.toMutableMap().apply { put("SequenceId", JsonPrimitive(resolvedId)) })
            }
            changes[key] = JsonObject(copied)
        }
        if (changes.isEmpty()) return result
        // Changed buttons keep their place; new ones go after the rest.
        val buttons = mutableListOf<JsonElement>()
        for (element in (touch["Buttons"] as? JsonArray).orEmpty()) {
            val button = element as? JsonObject
            val key = if (button?.text("__type") == "HardRemoteButton") touchHardKey(button.text("ButtonKey").orEmpty()) else ""
            if (key.isEmpty() || key !in changes) {
                buttons.add(element)
                continue
            }
            changes.remove(key)?.let { buttons.add(it) }
        }
        changes.values.filterNotNull().forEach { buttons.add(it) }
        result[index] = JsonObject(
            touch.toMutableMap().apply {
                put("Buttons", JsonArray(buttons))
                put("Sequences", JsonArray(touchSequences))
                put("DateModified", JsonPrimitive(now))
            }
        )
        return result
    }

    data class BuiltActivityGraph(
        val activityId: String,
        val name: String,
        val activityList: JsonObject,
        val mapList: JsonObject,
        val functionList: JsonObject,
    )

    /** The Touch's number-pad slots, as Logitech's own activity maps lay the pad out:
     *  1-9 at slots 0-8 and 0 at slot 10, each in the pad's own group (FunctionGroupType 2). */
    private val TOUCH_PAD_SLOTS = listOf(
        "Number1" to ("1" to 0), "Number2" to ("2" to 1), "Number3" to ("3" to 2),
        "Number4" to ("4" to 3), "Number5" to ("5" to 4), "Number6" to ("6" to 5),
        "Number7" to ("7" to 6), "Number8" to ("8" to 7), "Number9" to ("9" to 8),
        "Number0" to ("0" to 10),
    )

    private fun touchSoftButton(
        group: Int, slot: Int, label: String, deviceId: String, commandName: String,
        functionId: Int, activityId: Int, buttonId: Int,
    ): JsonObject = JsonObject(
        mapOf(
            "FunctionGroupType" to JsonPrimitive(group),
            "ButtonImageKey" to JsonNull,
            "ImageId-" to JsonPrimitive(0),
            "MenuItem" to JsonObject(
                mapOf("IndexInMenu" to JsonPrimitive(slot), "MenuName" to JsonPrimitive("Activity.$activityId"))
            ),
            "ButtonId" to JsonPrimitive(buttonId),
            "ButtonState" to JsonPrimitive(1),
            "ButtonAction" to JsonObject(
                mapOf(
                    "DeviceId-" to JsonPrimitive(deviceId.toIntOrNull() ?: 0),
                    "__type" to JsonPrimitive("ButtonCommandAction"),
                    "FunctionId-" to JsonPrimitive(functionId),
                    "Order" to JsonPrimitive(0),
                    "CommandName" to JsonPrimitive(commandName),
                    "EventType" to JsonPrimitive(0),
                    "Id" to JsonPrimitive(0),
                )
            ),
            "TextOnRemote" to JsonPrimitive(label),
            "__type" to JsonPrimitive("SoftRemoteButton"),
            "ButtonImagePath" to JsonNull,
            "ButtonDoublePressAction" to JsonNull,
            "ButtonLongPressAction" to JsonNull,
        )
    )

    /**
     * Member device priority for seeding the Touch number pad when the wizard draft itself has
     * no Number0-9 mapping (for example, a movie activity whose player has no digit commands
     * while the display TV does). Follows the same role chain as preferredDeviceForButtonKey,
     * then any remaining activity members in draft order. If no member device has digit commands,
     * seeding nothing remains correct.
     */
    private val PAD_ROLE_ORDER = listOf(
        "ChannelChangingActivityRole",
        "PlayGameActivityRole",
        "PlayMovieActivityRole",
        "PlayMediaActivityRole",
        "KeyboardTextEntryActivityRole",
        "DisplayActivityRole",
    )

    private val PAD_ALIASES_BY_KEY: Map<String, String> =
        RemoteLayout.REMOTE_BUTTONS
            .mapNotNull { b -> b.canonicalButtonKey?.let { key -> key to b.aliases } }
            .filter { (key, _) -> key.matches(Regex("^Number\\d$")) }
            .toMap()

    private fun padMemberDeviceIds(roles: List<WizardRoleDraft>): List<String> {
        val ordered = mutableListOf<String>()
        for (roleType in PAD_ROLE_ORDER) {
            for (r in roles) {
                if (r.deviceId.isNotBlank() && r.roleType.contains(roleType)) {
                    ordered.add(r.deviceId)
                }
            }
        }
        for (r in roles) {
            if (r.deviceId.isNotBlank()) ordered.add(r.deviceId)
        }
        return ordered.distinct()
    }

    /**
     * A brand-new activity's on-screen buttons on the Touch, seeded from the wizard's own
     * mapping (or member devices' digit commands in role priority order when the draft has no
     * Number0-9 mappings) the way Logitech's setup did: the number pad and the first member
     * command the wizard's keys have no key for (Home). Mirrors wizard-model.js
     * seedTouchOnScreenButtons; existing activities are never reseeded.
     */
    private fun seedTouchOnScreenButtons(
        maps: List<JsonObject>,
        activityId: Int,
        draft: ActivityWizardDraft,
        snapshot: HubConfigSnapshot,
        alloc: IdAllocator,
        now: String,
    ): List<JsonObject> {
        val deviceCommands = buildMap<String, List<JsonObject>> {
            for (element in (snapshot.deviceList["DevicesWithFeatures"] as? JsonArray).orEmpty()) {
                val entry = element as? JsonObject ?: continue
                val device = entry["Device"] as? JsonObject ?: continue
                val id = (device["Id-"] as? JsonPrimitive)?.contentOrNull ?: continue
                put(
                    id,
                    (entry["Commands"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject },
                )
            }
        }
        val parsedCommands: Map<String, List<DeviceCommand>> = deviceCommands.mapValues { (_, cmds) ->
            cmds.mapNotNull { cObj ->
                val cName = cObj.text("Name") ?: return@mapNotNull null
                DeviceCommand(
                    name = cName,
                    functionId = cObj["FunctionId-"]?.jsonPrimitive?.intOrNull ?: 0,
                    keyCode = cObj.text("KeyCode").orEmpty(),
                    transportType = (cObj["TransportType"] as? JsonPrimitive)?.intOrNull ?: 1,
                )
            }
        }
        val padMembers = padMemberDeviceIds(draft.roles)
        return maps.map { map ->
            if (map.text("ButtonMapIdentifier") != "16417Activity$activityId") return@map map
            val buttons = (map["Buttons"] as? JsonArray).orEmpty()
            if (buttons.any { (it as? JsonObject)?.text("__type") == "SoftRemoteButton" }) return@map map
            val seeded = mutableListOf<JsonElement>()
            for ((key, pad) in TOUCH_PAD_SLOTS) {
                val mapping = draft.buttons[key]?.takeIf { it.commandName.isNotBlank() }
                var deviceId = mapping?.deviceId
                var commandName = mapping?.commandName
                var functionId = mapping?.functionId ?: 0
                if (commandName.isNullOrBlank()) {
                    val aliases = PAD_ALIASES_BY_KEY[key].orEmpty()
                    for (id in padMembers) {
                        val matched = RemoteLayout.matchCommand(parsedCommands[id].orEmpty(), aliases)
                        if (matched != null && matched.name.isNotBlank()) {
                            deviceId = id
                            commandName = matched.name
                            functionId = matched.functionId
                            break
                        }
                    }
                }
                if (deviceId.isNullOrBlank() || commandName.isNullOrBlank()) continue
                seeded.add(
                    touchSoftButton(
                        group = 2, slot = pad.second, label = pad.first,
                        deviceId = deviceId, commandName = commandName,
                        functionId = functionId, activityId = activityId,
                        buttonId = alloc.allocateId(),
                    )
                )
            }
            val members = draft.roles
                .sortedBy { if (it.roleType.startsWith("Play")) 0 else 1 }
                .map { it.deviceId }
                .filter { it.isNotBlank() }
                .distinct()
            outer@ for (id in members) {
                val home = deviceCommands[id].orEmpty().firstOrNull {
                    it.text("Name")?.equals("Home", ignoreCase = true) == true
                } ?: continue
                val onHardKey = buttons.any { element ->
                    val button = element as? JsonObject
                    if (button?.text("__type") != "HardRemoteButton") return@any false
                    val action = button.get("ButtonAction") as? JsonObject ?: return@any false
                    (action.get("DeviceId-") as? JsonPrimitive)?.contentOrNull == id &&
                        ((action.get("CommandName") as? JsonPrimitive)?.contentOrNull)
                            ?.equals("Home", ignoreCase = true) == true
                }
                if (!onHardKey) {
                    seeded.add(
                        touchSoftButton(
                            group = 0, slot = 0, label = "Home",
                            deviceId = id, commandName = home.text("Name") ?: "Home",
                            functionId = home["FunctionId-"]?.jsonPrimitive?.intOrNull ?: 0,
                            activityId = activityId, buttonId = alloc.allocateId(),
                        )
                    )
                }
                break@outer
            }
            if (seeded.isEmpty()) return@map map
            JsonObject(
                map.toMutableMap().apply {
                    put("Buttons", JsonArray(buttons + seeded))
                    put("DateModified", JsonPrimitive(now))
                }
            )
        }
    }

    /**
     * Build the three replacement resources (`activityList`, `mapList`, `functionList`)
     * for a wizard draft, preserving non-wizard-owned maps (`16420Activity<ID>`, second surfaces)
     * and pruning any action-less buttons.
     *
     * [remotes]: EquadIDs of paired RF remotes when known (from `GET /api/remotes`), so a paired
     * screen remote (`16417`) on an offline hub without cloud maps still gets `16417Activity<id>`.
     */
    fun buildActivityGraph(
        snapshot: HubConfigSnapshot,
        draft: ActivityWizardDraft,
        remotes: Collection<String> = emptyList(),
    ): BuiltActivityGraph {
        val alloc = IdAllocator(
            listOf(snapshot.activityList, snapshot.mapList, snapshot.functionList, snapshot.deviceList)
        )
        val now = "/Date(${System.currentTimeMillis()}+0000)/"
        val currentActivities = ((snapshot.activityList["Activities"] as? JsonArray) ?: JsonArray(emptyList()))
            .mapNotNull { it as? JsonObject }
            .toMutableList()

        val editId = draft.editActivityId
        val targetActivityId: Int
        val baseActivityObj: JsonObject

        if (!editId.isNullOrBlank()) {
            val idx = currentActivities.indexOfFirst { it["Id-"]?.jsonPrimitive?.content == editId }
            require(idx >= 0) { "The activity being edited ($editId) no longer exists in this config." }
            baseActivityObj = currentActivities[idx]
            targetActivityId = baseActivityObj["Id-"]?.jsonPrimitive?.intOrNull ?: editId.toInt()
        } else {
            targetActivityId = alloc.allocateId()
            baseActivityObj = createBlankActivityJson(targetActivityId, currentActivities.size, now)
            currentActivities.add(baseActivityObj)
        }

        val cleanName = draft.name.trim().ifEmpty { "New Activity" }
        val existingRolesForReuse = (baseActivityObj["Roles"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }
        val rolesJson = composeRolesJson(
            draft.roles, alloc, draft.powerOnOrder, draft.powerOffOrder, existingRolesForReuse,
            defaultDelays = editId.isNullOrBlank(),
        )
        val favDeviceId = draft.roles.firstOrNull {
            it.roleType in app.melodious.protocol.model.Favorites.FAVORITE_ROLES && it.deviceId.isNotBlank()
        }?.deviceId
        val autoTuningDefault = editId.isNullOrBlank() && favDeviceId != null && currentActivities.none { other ->
            other["Id-"]?.jsonPrimitive?.content != targetActivityId.toString() &&
                (other["Roles"] as? JsonArray).orEmpty().any { r ->
                    val ro = r as? JsonObject ?: return@any false
                    ro["__type"]?.jsonPrimitive?.contentOrNull in app.melodious.protocol.model.Favorites.FAVORITE_ROLES &&
                        ro["DeviceId-"]?.jsonPrimitive?.contentOrNull == favDeviceId
                }
        }
        val updatedActivity = JsonObject(
            baseActivityObj.toMutableMap().apply {
                put("Name", JsonPrimitive(cleanName))
                put("ActivityDisplayName", JsonPrimitive(cleanName))
                put("Type", JsonPrimitive(draft.type))
                put("DateModified", JsonPrimitive(now))
                put("Roles", rolesJson)
                if (autoTuningDefault) put("IsTuningDefault", JsonPrimitive(true))
                draft.enterSteps?.let { put("EnterActions", activityActionsJson(it)) }
                draft.leaveSteps?.let { put("LeaveActions", activityActionsJson(it)) }
            }
        )

        val replaceIdx = currentActivities.indexOfFirst {
            it["Id-"]?.jsonPrimitive?.content == targetActivityId.toString()
        }
        currentActivities[replaceIdx] = updatedActivity

        val existingMaps = ((snapshot.mapList["ButtonMaps"] as? JsonArray) ?: JsonArray(emptyList()))
            .mapNotNull { it as? JsonObject }
        val existingWizardMap = existingMaps.firstOrNull {
            isWizardOwnedActivityMap(it, targetActivityId.toString())
        }
        val wizardMap = composeWizardButtonMap(
            draft = draft,
            activityId = targetActivityId,
            existingMaps = existingMaps,
            alloc = alloc,
            existingWizardMap = existingWizardMap,
            now = now,
        )

        val keyboardDeviceIds = draft.roles
            .filter { it.roleType.contains("KeyboardTextEntryActivityRole") && it.deviceId.isNotBlank() }
            .map { it.deviceId }

        val mergedMaps = mirrorTouchHardButtons(
            maps = mergeActivityButtonMaps(
                buttonMaps = existingMaps,
                activityId = targetActivityId,
                wizardMap = wizardMap,
                keyboardDeviceIds = keyboardDeviceIds,
                snapshot = snapshot,
                alloc = alloc,
                now = now,
            ),
            activityId = targetActivityId,
            wizardMap = wizardMap,
            previousWizardMap = existingWizardMap,
            alloc = alloc,
            now = now,
            remotes = remotes,
        )
        val finalMaps = if (editId.isNullOrBlank()) {
            seedTouchOnScreenButtons(mergedMaps, targetActivityId, draft, snapshot, alloc, now)
        } else {
            mergedMaps
        }

        val existingFunctions = ((snapshot.functionList["FunctionMaps"] as? JsonArray) ?: JsonArray(emptyList()))
            .mapNotNull { it as? JsonObject }
            .toMutableList()
        val hasFunctionMap = existingFunctions.any {
            it["__type"]?.jsonPrimitive?.content?.contains("ActivityFunctionMap") == true &&
                it["ActivityId-"]?.jsonPrimitive?.content == targetActivityId.toString()
        }
        if (!hasFunctionMap) {
            existingFunctions.add(
                JsonObject(
                    mapOf(
                        "UIModeName" to JsonPrimitive("Functions.UserConfigurator.$targetActivityId"),
                        "__type" to JsonPrimitive("ActivityFunctionMap"),
                        "ActivityId-" to JsonPrimitive(targetActivityId),
                        "FunctionGroups" to JsonArray(emptyList()),
                    )
                )
            )
        }

        return BuiltActivityGraph(
            activityId = targetActivityId.toString(),
            name = cleanName,
            activityList = JsonObject(
                snapshot.activityList.toMutableMap().apply {
                    put("Activities", JsonArray(currentActivities))
                }
            ),
            mapList = JsonObject(
                snapshot.mapList.toMutableMap().apply {
                    put("ButtonMaps", JsonArray(finalMaps))
                }
            ),
            functionList = JsonObject(
                snapshot.functionList.toMutableMap().apply {
                    put("FunctionMaps", JsonArray(existingFunctions))
                }
            ),
        )
    }

    /**
     * Delete an activity and all of its associated ButtonMaps and ActivityFunctionMaps.
     */
    fun buildDeleteActivityGraph(snapshot: HubConfigSnapshot, activityId: String): BuiltActivityGraph {
        val remainingActivities = ((snapshot.activityList["Activities"] as? JsonArray) ?: JsonArray(emptyList()))
            .mapNotNull { it as? JsonObject }
            .filterNot { it["Id-"]?.jsonPrimitive?.content == activityId }

        val now = "/Date(${System.currentTimeMillis()}+0000)/"
        val remainingMaps = ((snapshot.mapList["ButtonMaps"] as? JsonArray) ?: JsonArray(emptyList()))
            .mapNotNull { it as? JsonObject }
            .filterNot { it["ActivityId-"]?.jsonPrimitive?.content == activityId }
            .map { clearActivityActions(it, activityId, now) }

        val remainingFunctions = ((snapshot.functionList["FunctionMaps"] as? JsonArray) ?: JsonArray(emptyList()))
            .mapNotNull { it as? JsonObject }
            .filterNot {
                it["__type"]?.jsonPrimitive?.content?.contains("ActivityFunctionMap") == true &&
                    it["ActivityId-"]?.jsonPrimitive?.content == activityId
            }

        return BuiltActivityGraph(
            activityId = activityId,
            name = "",
            activityList = JsonObject(
                snapshot.activityList.toMutableMap().apply {
                    put("Activities", JsonArray(remainingActivities))
                }
            ),
            mapList = JsonObject(
                snapshot.mapList.toMutableMap().apply {
                    put("ButtonMaps", JsonArray(remainingMaps))
                }
            ),
            functionList = JsonObject(
                snapshot.functionList.toMutableMap().apply {
                    put("FunctionMaps", JsonArray(remainingFunctions))
                }
            ),
        )
    }

    private val ACTION_FIELDS = listOf("ButtonAction", "ButtonLongPressAction", "ButtonDoublePressAction")

    /**
     * The hub refuses a MapList that still starts a deleted activity anywhere (a Smart Control
     * activity button, say), so those actions become null. A button left with no action goes,
     * except in a root map: an action-less button in an activity map stops the paired remote,
     * while Logitech's root maps keep empty ones. Same rule as `deleteActivityResources` in
     * `wizard-model.js`.
     */
    private fun clearActivityActions(map: JsonObject, activityId: String, now: String): JsonObject {
        val buttons = map["Buttons"] as? JsonArray ?: return map
        val isRoot = map["__type"]?.jsonPrimitive?.contentOrNull?.contains("RootButtonMap") == true
        var changed = false
        val kept = buttons.mapNotNull { element ->
            val button = element as? JsonObject ?: return@mapNotNull element
            val cleared = ACTION_FIELDS.filter { field ->
                (button[field] as? JsonObject)?.get("ActivityId-")?.jsonPrimitive?.contentOrNull == activityId
            }
            if (cleared.isEmpty()) return@mapNotNull element
            changed = true
            val updated = JsonObject(button.toMutableMap().apply { cleared.forEach { put(it, JsonNull) } })
            if (isRoot || ACTION_FIELDS.any { updated[it] is JsonObject }) updated else null
        }
        if (!changed) return map
        return JsonObject(
            map.toMutableMap().apply {
                put("Buttons", JsonArray(kept))
                if (containsKey("DateModified")) put("DateModified", JsonPrimitive(now))
            }
        )
    }

    /** Power-on priority by job (§6.3): display, volume, players, channel/keyboard. */
    val ROLE_RANK: Map<String, Int> = listOf(
        "DisplayActivityRole", "VolumeActivityRole", "PlayMovieActivityRole",
        "PlayGameActivityRole", "PlayMediaActivityRole", "ChannelChangingActivityRole",
        "KeyboardTextEntryActivityRole", POWER_ONLY_ROLE_TYPE,
    ).withIndex().associate { (i, type) -> type to i }

    /**
     * Job types the picker still offers (#292): every unused type, plus power-only
     * always — any number of devices can have it. `order` is the client's list
     * (protocol `ROLE_TYPES` or UI `RoleLabels.order`).
     */
    fun availableRoleTypes(roles: List<WizardRoleDraft>, order: List<String> = ROLE_TYPES.map { it.type }): List<String> {
        val used = roles.map { it.roleType }.toSet()
        return order.filter { it == POWER_ONLY_ROLE_TYPE || it !in used }
    }

    /** Default wait before the next device turns on, for a new activity (§6.3). */
    fun defaultPowerDelay(roleType: String): Int = when (roleType) {
        "DisplayActivityRole" -> 2500
        "VolumeActivityRole" -> 1500
        else -> 1000
    }

    /**
     * Power-on/off order per device. Orders are table indexes in the stock loader
     * (`userconfigreader.lua:216,270`), so every device gets a distinct value or actions vanish.
     * Devices the caller didn't order (a new activity orders none) follow in job
     * priority; an edited activity passes the hub's saved order, so it is kept.
     */
    fun devicePowerOrders(roles: List<WizardRoleDraft>, preferred: List<String>): Map<String, Int> {
        val roleDevices = roles.map { it.deviceId }.filter { it.isNotBlank() }.distinct()
        val rank = { id: String ->
            roles.filter { it.deviceId == id }.minOfOrNull { ROLE_RANK[it.roleType] ?: 99 } ?: 99
        }
        val rest = roleDevices.filterNot { it in preferred }
            .sortedWith(compareBy({ rank(it) }, { roleDevices.indexOf(it) }))
        val ordered = preferred.filter { it in roleDevices } + rest
        return ordered.withIndex().associate { (i, id) -> id to i + 1 }
    }

    /** Start/end steps in hub form: `ActionOrder` must be unique, so it is the list position. */
    fun activityActionsJson(steps: List<SequenceStep>): JsonArray = JsonArray(steps.mapIndexed { i, step ->
        when (step) {
            is SequenceStep.Command -> JsonObject(
                mapOf(
                    "__type" to JsonPrimitive("CommandActivityAction"),
                    "ActionOrder" to JsonPrimitive(i),
                    "DeviceId-" to JsonPrimitive(step.deviceId.toLongOrNull() ?: 0),
                    "CommandName" to JsonPrimitive(step.command),
                    // Held step (#248): Duration in ms, null for a normal tap.
                    "Duration" to (step.holdMs?.let(::JsonPrimitive) ?: JsonNull),
                )
            )
            is SequenceStep.Delay -> JsonObject(
                mapOf(
                    "__type" to JsonPrimitive("DelayActivityAction"),
                    "ActionOrder" to JsonPrimitive(i),
                    "Duration" to JsonPrimitive(step.seconds),
                )
            )
        }
    })

    /**
     * Reads EnterActions/LeaveActions back. Returns null when the list holds anything the editor
     * can't represent (channel or home-control actions), so the caller keeps it untouched.
     */
    fun parseActivityActions(actions: JsonElement?): List<SequenceStep>? {
        val items = (actions as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }
            .sortedBy { it["ActionOrder"]?.jsonPrimitive?.intOrNull ?: 0 }
        val steps = items.map { action ->
            val type = action["__type"]?.jsonPrimitive?.contentOrNull.orEmpty()
            when {
                type.contains("CommandActivityAction") -> {
                    val deviceId = action["DeviceId-"]?.jsonPrimitive?.contentOrNull ?: return null
                    val command = action["CommandName"]?.jsonPrimitive?.contentOrNull ?: return null
                    // A non-numeric Duration is kept untouched (unedited) rather than dropped.
                    val duration = action["Duration"]
                    val holdMs = when {
                        duration == null || duration is JsonNull -> null
                        duration is JsonPrimitive && duration.doubleOrNull != null ->
                            duration.doubleOrNull!!.toInt().takeIf { it > 0 }
                        else -> return null
                    }
                    SequenceStep.Command(deviceId, command, holdMs = holdMs)
                }
                type.contains("DelayActivityAction") ->
                    SequenceStep.Delay(action["Duration"]?.jsonPrimitive?.doubleOrNull ?: return null)
                else -> return null
            }
        }
        return steps
    }

    private fun composeRolesJson(
        roles: List<WizardRoleDraft>,
        alloc: IdAllocator,
        powerOnOrder: List<String> = emptyList(),
        powerOffOrder: List<String> = emptyList(),
        existingRoles: List<JsonObject> = emptyList(),
        defaultDelays: Boolean = false,
    ): JsonArray {
        val onOrders = devicePowerOrders(roles, powerOnOrder)
        val offOrders = devicePowerOrders(roles, powerOffOrder.ifEmpty { powerOnOrder })
        // A device's wait is shared by its jobs. On a new activity an unset wait
        // takes the default of the device's highest-priority job; a set value —
        // including 0 — is kept. On edit nothing is defaulted (§6.3).
        val delayByDevice: Map<String, Int> = if (!defaultDelays) emptyMap() else buildMap {
            for (role in roles) role.powerDelay?.let { putIfAbsent(role.deviceId, it) }
            for ((deviceId, deviceRoles) in roles.groupBy { it.deviceId }) {
                if (deviceId !in this) {
                    val best = deviceRoles.minByOrNull { ROLE_RANK[it.roleType] ?: 99 }
                    put(deviceId, defaultPowerDelay(best?.roleType ?: ""))
                }
            }
        }
        // P06 #8: reuse role and SelectedInput IDs by (device, type, input).
        val byKey = existingRoles.groupBy {
            "${it["DeviceId-"]?.jsonPrimitive?.content}|${it["__type"]?.jsonPrimitive?.content}"
        }
        val used = mutableSetOf<JsonObject>()
        val items = roles.map { role ->
            val order = onOrders[role.deviceId] ?: 1
            // Power-only (#292) carries no input even when the device has another job with one.
            val effectiveInput = if (role.roleType == POWER_ONLY_ROLE_TYPE) null else role.input
            val key = "${role.deviceId}|${role.roleType}"
            val candidates = (byKey[key] ?: emptyList()).filter { it !in used }
            val reuse = candidates.firstOrNull {
                (it["SelectedInput"] as? JsonObject)?.get("Name")?.jsonPrimitive?.contentOrNull == effectiveInput
            } ?: candidates.firstOrNull()
            if (reuse != null) used.add(reuse)
            val inputId = if (!effectiveInput.isNullOrBlank()) {
                val reusedInputId = (reuse?.get("SelectedInput") as? JsonObject)?.get("Id-")?.jsonPrimitive?.intOrNull
                val reusedName = (reuse?.get("SelectedInput") as? JsonObject)?.get("Name")?.jsonPrimitive?.contentOrNull
                if (reusedInputId != null && reusedName == effectiveInput) reusedInputId else alloc.allocateId()
            } else null
            val selectedInput = if (!effectiveInput.isNullOrBlank()) {
                JsonObject(
                    mapOf(
                        "ChannelNumber" to JsonNull,
                        "Id-" to JsonPrimitive(inputId ?: alloc.allocateId()),
                        "Name" to JsonPrimitive(effectiveInput),
                    )
                )
            } else {
                JsonNull
            }
            JsonObject(
                mapOf(
                    "DeviceId-" to JsonPrimitive(role.deviceId.toInt()),
                    "SelectedInput" to selectedInput,
                    "PowerOffOrder" to JsonPrimitive(offOrders[role.deviceId] ?: order),
                    "__type" to JsonPrimitive(role.roleType),
                    "PowerOnOrder" to JsonPrimitive(order),
                    "NextDevicePowerOnDelay" to ((role.powerDelay ?: delayByDevice[role.deviceId])?.let { JsonPrimitive(it) } ?: JsonNull),
                    "Id-" to JsonPrimitive(reuse?.get("Id-")?.jsonPrimitive?.intOrNull ?: alloc.allocateId()),
                )
            )
        }
        return JsonArray(items)
    }

    private fun commandActionJson(
        deviceId: Int,
        commandName: String,
        functionId: Int,
        eventType: Int,
    ): JsonObject = JsonObject(
        mapOf(
            "DeviceId-" to JsonPrimitive(deviceId),
            "__type" to JsonPrimitive("ButtonCommandAction"),
            "FunctionId-" to JsonPrimitive(functionId),
            "Order" to JsonPrimitive(0),
            "CommandName" to JsonPrimitive(commandName),
            "EventType" to JsonPrimitive(eventType),
            "Id" to JsonPrimitive(0),
        )
    )

    private fun composeWizardButtonMap(
        draft: ActivityWizardDraft,
        activityId: Int,
        existingMaps: List<JsonObject>,
        alloc: IdAllocator,
        existingWizardMap: JsonObject?,
        now: String,
    ): JsonObject {
        // P06 #8: reuse ButtonIds by ButtonKey so an unchanged save keeps identities.
        val existingByKey = (existingWizardMap?.get("Buttons") as? JsonArray).orEmpty()
            .mapNotNull { it as? JsonObject }
            .associateBy { it["ButtonKey"]?.jsonPrimitive?.content.orEmpty() }
        // The wizard map's sequences, carried into it from whichever map
        // holds the chosen sequence (#369): the engine resolves per map.
        val wizardSequences = ((existingWizardMap?.get("Sequences") as? JsonArray).orEmpty())
            .mapNotNull { it as? JsonObject }.toMutableList()
        fun resolvedSequenceAction(sequenceId: Int, eventType: Int): JsonObject {
            val source = findSequenceSource(existingMaps, activityId, sequenceId)
                ?: wizardSequences.firstOrNull { it["SequenceId"]?.jsonPrimitive?.intOrNull == sequenceId }
                ?: throw IllegalArgumentException("That sequence isn't on the hub any more.")
            val id = ensureSequenceIn(wizardSequences, source, alloc, existingMaps)
            return sequenceActionJson(id, eventType)
        }
        // Strict rule: never emit action-less buttons into an ActivityButtonMap!
        val buttons = draft.buttons.entries.mapNotNull { (buttonKey, mapping) ->
            val isSequencePress = mapping.pressSequenceId != null
            if (!isSequencePress && (mapping.commandName.isBlank() || mapping.deviceId.isBlank())) return@mapNotNull null
            val pressAction: JsonObject = if (isSequencePress) {
                resolvedSequenceAction(mapping.pressSequenceId!!, 1)
            } else {
                commandActionJson(
                    deviceId = mapping.deviceId.toInt(),
                    commandName = mapping.commandName,
                    functionId = mapping.functionId,
                    eventType = 1,
                )
            }
            val holdAction: JsonElement = when {
                mapping.holdSequenceId != null -> resolvedSequenceAction(mapping.holdSequenceId, 2)
                !mapping.holdCommandName.isNullOrBlank() && !mapping.holdDeviceId.isNullOrBlank() -> commandActionJson(
                    deviceId = mapping.holdDeviceId.toInt(),
                    commandName = mapping.holdCommandName,
                    functionId = mapping.holdFunctionId,
                    eventType = 2,
                )
                else -> JsonNull
            }
            // P06 #3: preserve double-press (Touch and hub both honor it).
            val doubleAction = if (!mapping.doublePressCommandName.isNullOrBlank() && !mapping.doublePressDeviceId.isNullOrBlank()) {
                commandActionJson(
                    deviceId = mapping.doublePressDeviceId.toInt(),
                    commandName = mapping.doublePressCommandName,
                    functionId = mapping.doublePressFunctionId,
                    eventType = 3,
                )
            } else {
                (existingByKey[buttonKey]?.get("ButtonDoublePressAction") as? JsonObject)?.let { it } ?: JsonNull
            }
            JsonObject(
                mapOf(
                    "ButtonId" to JsonPrimitive(existingByKey[buttonKey]?.get("ButtonId")?.jsonPrimitive?.intOrNull ?: alloc.allocateId()),
                    "__type" to JsonPrimitive("HardRemoteButton"),
                    "ButtonAction" to pressAction,
                    "ButtonDoublePressAction" to doubleAction,
                    "FunctionGroupType" to JsonPrimitive(if (buttonKey.matches(Regex("^Number\\d$"))) 2 else 0),
                    "ButtonState" to JsonPrimitive(1),
                    "ButtonKey" to JsonPrimitive(buttonKey),
                    "ButtonLongPressAction" to holdAction,
                )
            )
        }

        val surfaceSource = existingMaps.firstOrNull {
            it["__type"]?.jsonPrimitive?.content == "ActivityButtonMap" &&
                it["ButtonMapIdentifier"]?.jsonPrimitive?.content?.startsWith("16414Activity") == true
        } ?: existingMaps.firstOrNull {
            it["__type"]?.jsonPrimitive?.content == "ActivityButtonMap"
        }

        val baseMap = existingWizardMap?.toMutableMap() ?: mutableMapOf()
        val existingMapId = baseMap["ButtonMapId-"]?.jsonPrimitive?.intOrNull ?: 0
        if (existingMapId <= 0) {
            baseMap["ButtonMapId-"] = JsonPrimitive(alloc.allocateMapId())
        }
        for (surfKey in listOf("ButtonMapSurfaceId-", "RemoteId-", "SurfaceId-")) {
            if (baseMap[surfKey] == null || baseMap[surfKey] is JsonNull) {
                baseMap[surfKey] = surfaceSource?.get(surfKey) ?: JsonNull
            }
        }
        baseMap["ActivityId-"] = JsonPrimitive(activityId)
        baseMap["Buttons"] = JsonArray(buttons)
        baseMap["__type"] = JsonPrimitive("ActivityButtonMap")
        baseMap["ButtonMapIdentifier"] = JsonPrimitive(wizardMapIdentifier(activityId.toString()))
        baseMap["DateModified"] = JsonPrimitive(now)
        baseMap["Sequences"] = JsonArray(wizardSequences)
        return JsonObject(baseMap)
    }

    private fun composeKeyboardHidMap(
        activityId: Int,
        deviceId: String,
        snapshot: HubConfigSnapshot,
        sourceMap: JsonObject,
        alloc: IdAllocator,
        now: String,
    ): JsonObject? {
        val device = snapshot.devices.firstOrNull { it.id == deviceId } ?: return null
        val deviceIdInt = device.id.toIntOrNull() ?: return null
        val seen = HashSet<String>()
        val buttons = mutableListOf<JsonObject>()

        for (cmd in device.commands) {
            val key = when {
                cmd.name.matches(Regex("^[0-9]$")) -> "Number${cmd.name}"
                cmd.name == "Mute" -> "VolumeMute"
                cmd.name == "Select" -> "Enter"
                cmd.name in HID_DIRECT_COMMANDS -> cmd.name
                else -> ""
            }
            if (key.isEmpty() || !seen.add(key.lowercase())) continue
            buttons.add(
                JsonObject(
                    mapOf(
                        "ButtonId" to JsonPrimitive(alloc.allocateId()),
                        "__type" to JsonPrimitive("HardRemoteButton"),
                        "ButtonAction" to commandActionJson(deviceIdInt, cmd.name, cmd.functionId, 1),
                        "ButtonDoublePressAction" to JsonNull,
                        "FunctionGroupType" to JsonPrimitive(if (key.matches(Regex("^Number[0-9]$"))) 2 else 0),
                        "ButtonState" to JsonPrimitive(1),
                        "ButtonKey" to JsonPrimitive(key),
                        "ButtonLongPressAction" to JsonNull,
                    )
                )
            )
        }

        return JsonObject(
            mapOf(
                "ButtonMapId-" to JsonPrimitive(alloc.allocateMapId()),
                "ActivityId-" to JsonPrimitive(activityId),
                "Buttons" to JsonArray(buttons),
                "ButtonMapSurfaceId-" to (sourceMap["ButtonMapSurfaceId-"] ?: JsonNull),
                "RemoteId-" to (sourceMap["RemoteId-"] ?: JsonNull),
                "__type" to JsonPrimitive("ActivityButtonMap"),
                "ButtonMapIdentifier" to JsonPrimitive(hidMapIdentifier(activityId.toString())),
                "DateModified" to JsonPrimitive(now),
                "Sequences" to JsonArray(emptyList()),
                "SurfaceId-" to (sourceMap["SurfaceId-"] ?: JsonNull),
            )
        )
    }

    private fun mergeActivityButtonMaps(
        buttonMaps: List<JsonObject>,
        activityId: Int,
        wizardMap: JsonObject,
        keyboardDeviceIds: List<String>,
        snapshot: HubConfigSnapshot,
        alloc: IdAllocator,
        now: String,
    ): List<JsonObject> {
        val actIdStr = activityId.toString()
        val needsHid = keyboardDeviceIds.isNotEmpty()
        var wizardPlaced = false
        var hidPlaced = false
        val result = mutableListOf<JsonObject>()

        for (map in buttonMaps) {
            if (map["ActivityId-"]?.jsonPrimitive?.content != actIdStr) {
                result.add(map)
                continue
            }
            if (isWizardOwnedActivityMap(map, actIdStr)) {
                if (!wizardPlaced) {
                    result.add(wizardMap)
                    wizardPlaced = true
                }
                continue
            }
            if (isKeyboardHidActivityMap(map)) {
                if (needsHid && !hidPlaced) {
                    result.add(map)
                    hidPlaced = true
                }
                continue
            }
            // Preserve second-surface / non-wizard activity maps byte-for-byte
            result.add(map)
        }

        if (!wizardPlaced) {
            result.add(wizardMap)
        }

        if (needsHid && !hidPlaced) {
            val createdHid = composeKeyboardHidMap(
                activityId = activityId,
                deviceId = keyboardDeviceIds.first(),
                snapshot = snapshot,
                sourceMap = wizardMap,
                alloc = alloc,
                now = now,
            )
            if (createdHid != null) {
                result.add(createdHid)
            }
        }

        return result
    }

    private fun createBlankActivityJson(id: Int, order: Int, now: String): JsonObject = JsonObject(
        mapOf(
            "AccountId-" to JsonPrimitive(0),
            "Alternatives" to JsonArray(emptyList()),
            "BaseImageUri" to JsonNull,
            "DefaultChannel" to JsonNull,
            "DefaultStation" to JsonNull,
            "DefaultStationName" to JsonNull,
            "EnterActions" to JsonArray(emptyList()),
            "Icon" to JsonNull,
            "ImageKey" to JsonNull,
            "IsDefault" to JsonPrimitive(false),
            "IsMultiZone" to JsonPrimitive(false),
            "IsTuningDefault" to JsonPrimitive(false),
            "LeaveActions" to JsonArray(emptyList()),
            "StartScreen" to JsonNull,
            "State" to JsonPrimitive(0),
            "SuggestedDisplay" to JsonNull,
            "Zones" to JsonArray(emptyList()),
            "Id-" to JsonPrimitive(id),
            "Name" to JsonPrimitive("New Activity"),
            "ActivityDisplayName" to JsonPrimitive("New Activity"),
            "ActivityOrder" to JsonPrimitive(order),
            "ActivityGroup" to JsonPrimitive(1),
            "Type" to JsonPrimitive(1),
            "DateCreated" to JsonPrimitive(now),
            "DateModified" to JsonPrimitive(now),
            "Roles" to JsonArray(emptyList()),
        )
    )
}
