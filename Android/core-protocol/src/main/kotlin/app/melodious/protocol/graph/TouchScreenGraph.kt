package app.melodious.protocol.graph

import app.melodious.protocol.model.HubConfigSnapshot
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonPrimitive

/** One step of a sequence, or the single action of an on-screen button. */
sealed interface SequenceStep {
    /**
     * [holdMs] is how long the hub keeps the command pressed, in milliseconds: the step's
     * `Duration` on a `CommandActivityAction` / sequence `ButtonCommandAction` (#248). Only
     * activity start/end steps and sequence steps carry it; a single on-screen button command
     * never does. Null is a normal tap.
     */
    data class Command(
        val deviceId: String,
        val command: String,
        val functionId: Int = 0,
        val holdMs: Int? = null,
    ) : SequenceStep
    data class Delay(val seconds: Double) : SequenceStep
}

/** What an on-screen button does: send one command, or run a named sequence. */
sealed interface SoftButtonAction {
    data class Command(val step: SequenceStep.Command) : SoftButtonAction
    data class RunSequence(val sequenceKey: String) : SoftButtonAction
}

/** What a long press on an ordinary on-screen button does: device command, start activity, or run sequence. */
sealed interface SoftHoldAction {
    data class Command(val step: SequenceStep.Command) : SoftHoldAction
    data class StartActivity(val activityId: String) : SoftHoldAction
    data class RunSequence(val sequenceKey: String) : SoftHoldAction
}

/**
 * An editable on-screen button. [buttonId] and [original] are set for buttons that already exist
 * on the hub, so unknown fields (images, double-press, Logitech-only keys) survive a save.
 * [pressMode] ('standard' | 'oneShot' | 'custom') and [longPress]/[longAction] allow configuring hold
 * semantics on ordinary on-screen buttons (FunctionGroupType 0, #190, #248); when null, P11 defaults
 * and any existing long-press on [original] apply.
 */
data class SoftButtonDraft(
    val label: String,
    val action: SoftButtonAction,
    val buttonId: Int? = null,
    val original: JsonObject? = null,
    val pressMode: String? = null,
    val longPress: SequenceStep.Command? = null,
    val longAction: SoftHoldAction? = null,
)

/** [key] identifies the sequence inside the editor; existing sequences use their SequenceId. */
data class SequenceDraft(
    val key: String,
    val name: String,
    val steps: List<SequenceStep>,
    val sequenceId: Int? = null,
)

data class TouchScreenDraft(
    val activityId: String,
    val buttons: List<SoftButtonDraft>,
    val sequences: List<SequenceDraft>,
)

/**
 * Reads and rewrites an activity's touch-screen map (`16417Activity<id>`): its labelled on-screen
 * buttons and the sequences they run. Hard-button mappings, number-pad buttons and Touch-only
 * client actions on the same map are carried through untouched.
 */
object TouchScreenGraph {
    private const val NUMPAD_GROUP = 2

    fun identifier(activityId: String) = "16417Activity$activityId"

    private fun maps(snapshot: HubConfigSnapshot): List<JsonObject> =
        (snapshot.mapList["ButtonMaps"] as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }

    private fun JsonObject.str(key: String): String? = (this[key] as? JsonPrimitive)?.contentOrNull

    private fun isEditable(button: JsonObject): Boolean {
        if (button.str("__type") != "SoftRemoteButton") return false
        if ((button["FunctionGroupType"] as? JsonPrimitive)?.intOrNull == NUMPAD_GROUP) return false
        val action = button["ButtonAction"] as? JsonObject ?: return false
        val type = action.str("__type")
        // P06 #6: malformed command buttons (missing DeviceId-/CommandName)
        // are not editable; they ride through untouched instead of being deleted.
        return when (type) {
            "ButtonCommandAction" -> commandStep(action) != null
            "ButtonSequenceAction" -> true
            else -> false
        }
    }

    fun read(snapshot: HubConfigSnapshot, activityId: String): TouchScreenDraft {
        val map = maps(snapshot).firstOrNull { it.str("ButtonMapIdentifier") == identifier(activityId) }

        // Sequences live per map, on any remote's map for this activity (#369):
        // read the screen map's first, then the hard-key remotes', so a hub
        // with no screen remote still offers its sequences here.
        val sequences = storedSequences(snapshot, activityId).map { (id, seq) ->
            SequenceDraft(
                key = id.toString(),
                name = seq.str("Name").orEmpty().ifBlank { "Sequence" },
                steps = parseSteps(seq["Actions"]),
                sequenceId = id,
            )
        }
        if (map == null) return TouchScreenDraft(activityId, emptyList(), sequences)

        val buttons = (map["Buttons"] as? JsonArray).orEmpty()
            .mapNotNull { it as? JsonObject }
            .filter(::isEditable)
            .sortedBy { (it["MenuItem"] as? JsonObject)?.get("IndexInMenu")?.jsonPrimitive?.intOrNull ?: Int.MAX_VALUE }
            .mapNotNull { btn ->
                val action = btn["ButtonAction"] as JsonObject
                val parsed: SoftButtonAction = if (action.str("__type") == "ButtonSequenceAction") {
                    val seqId = (action["SequenceId"] as? JsonPrimitive)?.intOrNull ?: return@mapNotNull null
                    SoftButtonAction.RunSequence(seqId.toString())
                } else {
                    val step = commandStep(action) ?: return@mapNotNull null
                    SoftButtonAction.Command(step)
                }
                SoftButtonDraft(
                    label = btn.str("TextOnRemote").orEmpty().ifBlank { "Button" },
                    action = parsed,
                    buttonId = (btn["ButtonId"] as? JsonPrimitive)?.intOrNull,
                    original = btn,
                )
            }
        return TouchScreenDraft(activityId, buttons, sequences)
    }

    /** Steps in the order the hub runs them (`Order`), as `getSequenceActions` sorts them. */
    fun parseSteps(actions: JsonElement?): List<SequenceStep> =
        (actions as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }
            .sortedBy { (it["Order"] as? JsonPrimitive)?.intOrNull ?: 0 }
            .mapNotNull { action ->
                val type = action.str("__type").orEmpty()
                when {
                    type.contains("ButtonCommandAction") -> commandStep(action, withHold = true)
                    type.contains("ButtonDelayAction") ->
                        (action["Duration"] as? JsonPrimitive)?.doubleOrNull?.let { SequenceStep.Delay(it) }
                    else -> null
                }
            }

    private fun commandStep(action: JsonObject, withHold: Boolean = false): SequenceStep.Command? {
        val deviceId = action.str("DeviceId-") ?: return null
        val command = action.str("CommandName")?.takeIf { it.isNotBlank() } ?: return null
        // Only sequence steps read a hold time; a button's own command never carries one.
        val holdMs = if (!withHold) null else (action["Duration"] as? JsonPrimitive)
            ?.takeUnless { it is JsonNull }?.doubleOrNull?.toInt()?.takeIf { it > 0 }
        return SequenceStep.Command(deviceId, command, (action["FunctionId-"] as? JsonPrimitive)?.intOrNull ?: 0, holdMs)
    }

    /**
     * Replace (or create) the activity's touch-screen map with [draft]. activityList and
     * functionList are passed through unchanged; only this one map in mapList changes.
     */
    fun build(snapshot: HubConfigSnapshot, draft: TouchScreenDraft): ActivityGraphBuilder.BuiltActivityGraph {
        val alloc = ActivityGraphBuilder.IdAllocator(
            listOf(snapshot.activityList, snapshot.mapList, snapshot.functionList, snapshot.deviceList)
        )
        val all = maps(snapshot)
        val existing = all.firstOrNull { it.str("ButtonMapIdentifier") == identifier(draft.activityId) }
        val activityIdInt = draft.activityId.toInt()

        // Sequence ids are not ButtonMap/Button ids, so keep them unique across every map ourselves.
        val usedSequenceIds = all.flatMap { (it["Sequences"] as? JsonArray).orEmpty() }
            .mapNotNull { ((it as? JsonObject)?.get("SequenceId") as? JsonPrimitive)?.intOrNull }
            .toMutableSet()
        val sequenceIds = draft.sequences.associate { seq ->
            seq.key to (seq.sequenceId ?: generateSequence { alloc.allocateId() }.first { it !in usedSequenceIds }.also { usedSequenceIds += it })
        }
        val sequencesJson = JsonArray(draft.sequences.map { seq ->
            JsonObject(
                mapOf(
                    "SequenceId" to JsonPrimitive(sequenceIds.getValue(seq.key)),
                    "Name" to JsonPrimitive(seq.name.trim().ifBlank { "Sequence" }),
                    "Actions" to JsonArray(seq.steps.mapIndexed { i, step -> stepJson(step, i, includeHold = true) }),
                )
            )
        })

        // #369: on a hub with no screen remote there is no 16417 map to hold
        // sequences. A sequences-only save (no on-screen buttons) writes them
        // into the activity's hard-key map instead, buttons untouched, so a
        // Smart Control / Companion key can run them.
        val hasTouchSibling = all.any { it.str("ButtonMapIdentifier")?.startsWith("16417") == true }
        if (existing == null && draft.buttons.isEmpty() && !hasTouchSibling) {
            val target = listOf("16414", "16422", "16423").firstNotNullOfOrNull { prefix ->
                all.firstOrNull { it.str("ButtonMapIdentifier") == "${prefix}Activity${draft.activityId}" }
            }
            if (target != null) {
                val nowSeq = "/Date(${System.currentTimeMillis()}+0000)/"
                val newTarget = JsonObject(
                    target.toMutableMap().apply {
                        put("Sequences", sequencesJson)
                        put("DateModified", JsonPrimitive(nowSeq))
                    }
                )
                val mergedSeq = syncSequenceCopies(
                    all.map { if (it === target) newTarget else it }, newTarget, snapshot, draft, sequencesJson, nowSeq,
                )
                val seqActivityName = (snapshot.activityList["Activities"] as? JsonArray).orEmpty()
                    .mapNotNull { it as? JsonObject }
                    .firstOrNull { it.str("Id-") == draft.activityId }?.str("Name").orEmpty()
                return ActivityGraphBuilder.BuiltActivityGraph(
                    activityId = draft.activityId,
                    name = seqActivityName,
                    activityList = snapshot.activityList,
                    mapList = JsonObject(snapshot.mapList.toMutableMap().apply { put("ButtonMaps", JsonArray(mergedSeq)) }),
                    functionList = snapshot.functionList,
                )
            }
        }

        // P06 #5: slots are fixed. Existing buttons keep the slots they had, as
        // a set: they're handed out in the draft's order, so a Move swaps two
        // buttons' slots and nothing else changes. New buttons take the lowest
        // free slot (filling gaps first). Nothing renumbers.
        // Keep everything the editor doesn't own, and remember which menu slots are taken.
        val kept = (existing?.get("Buttons") as? JsonArray).orEmpty().mapNotNull { it as? JsonObject }.filterNot(::isEditable)
        val usedSlots = mutableSetOf<Int>()
        for (b in kept) {
            if (b.str("__type") == "SoftRemoteButton" && (b["FunctionGroupType"] as? JsonPrimitive)?.intOrNull != NUMPAD_GROUP) {
                slotOf(b)?.let { usedSlots.add(it) }
            }
        }
        val existingSlots = ArrayDeque(
            draft.buttons.filter { it.buttonId != null }.mapNotNull { slotOf(it.original) }.sorted()
        )
        usedSlots.addAll(existingSlots)
        fun freeSlot(): Int {
            var s = 0
            while (s in usedSlots) s += 1
            usedSlots.add(s)
            return s
        }

        val editorButtons = draft.buttons.mapNotNull { button ->
            val actionJson = when (val action = button.action) {
                is SoftButtonAction.Command -> stepJson(action.step, 0)
                is SoftButtonAction.RunSequence -> {
                    val seqId = sequenceIds[action.sequenceKey] ?: return@mapNotNull null
                    JsonObject(mapOf("__type" to JsonPrimitive("ButtonSequenceAction"), "SequenceId" to JsonPrimitive(seqId), "Order" to JsonPrimitive(0)))
                }
            }
            val base = button.original ?: blankSoftButton()
            val slot = if (button.buttonId != null && slotOf(button.original) != null) {
                existingSlots.removeFirst()
            } else {
                freeSlot()
            }
            val long = if (button.pressMode != null || button.longPress != null || button.longAction != null) {
                explicitLongPressFor(button, actionJson, sequenceIds)
            } else {
                longPressFor(button.original, actionJson)
            }
            JsonObject(
                base.toMutableMap().apply {
                    put("ButtonId", JsonPrimitive(button.buttonId ?: alloc.allocateId()))
                    put("TextOnRemote", JsonPrimitive(button.label.trim().ifBlank { "Button" }))
                    put("ButtonAction", actionJson)
                    put("MenuItem", JsonObject(mapOf("IndexInMenu" to JsonPrimitive(slot), "MenuName" to JsonPrimitive("Activity.${draft.activityId}"))))
                    if (long != null) put("ButtonLongPressAction", long)
                    // Double press, and a long press the row keeps, ride along via base.
                }
            )
        }

        val now = "/Date(${System.currentTimeMillis()}+0000)/"
        val newMap = JsonObject(
            (existing ?: blankMap(all, activityIdInt, alloc)).toMutableMap().apply {
                put("Buttons", JsonArray(kept + editorButtons))
                put("Sequences", sequencesJson)
                put("DateModified", JsonPrimitive(now))
            }
        )
        val merged = syncSequenceCopies(
            if (existing != null) all.map { if (it === existing) newMap else it } else all + newMap,
            newMap, snapshot, draft, sequencesJson, now,
        )

        val activityName = (snapshot.activityList["Activities"] as? JsonArray).orEmpty()
            .mapNotNull { it as? JsonObject }
            .firstOrNull { it.str("Id-") == draft.activityId }?.str("Name").orEmpty()
        return ActivityGraphBuilder.BuiltActivityGraph(
            activityId = draft.activityId,
            name = activityName,
            activityList = snapshot.activityList,
            mapList = JsonObject(snapshot.mapList.toMutableMap().apply { put("ButtonMaps", JsonArray(merged)) }),
            functionList = snapshot.functionList,
        )
    }

    /** The maps an activity's sequences are read from, the screen remote's first. */
    private val SEQUENCE_MAP_ORDER = listOf("16417", "16414", "16422", "16423")

    /**
     * The activity's sequences as the hub stores them, one per sequence: a copy in another
     * remote's map (the same id, or the same content under another id) is the same sequence.
     */
    private fun storedSequences(snapshot: HubConfigSnapshot, activityId: String): LinkedHashMap<Int, JsonObject> {
        val out = LinkedHashMap<Int, JsonObject>()
        val seenContent = HashSet<String>()
        for (prefix in SEQUENCE_MAP_ORDER) {
            val map = maps(snapshot).firstOrNull { it.str("ButtonMapIdentifier") == "${prefix}Activity$activityId" } ?: continue
            for (el in (map["Sequences"] as? JsonArray).orEmpty()) {
                val seq = el as? JsonObject ?: continue
                val id = (seq["SequenceId"] as? JsonPrimitive)?.intOrNull ?: continue
                if (id in out || !seenContent.add(sequenceContent(seq))) continue
                out[id] = seq
            }
        }
        return out
    }

    private fun sequenceContent(sequence: JsonObject): String =
        JsonObject(sequence.toMutableMap().apply { remove("SequenceId") }).toString()

    private fun runsSequence(action: JsonElement?, ids: Set<Int>): Boolean {
        val obj = action as? JsonObject ?: return false
        return obj.str("__type")?.contains("ButtonSequenceAction") == true &&
            (obj["SequenceId"] as? JsonPrimitive)?.intOrNull in ids
    }

    /**
     * The engine looks a sequence up in the pressed button's own map only, so the activity's
     * other maps (one per remote) hold their own copies, under the same id or, when the web
     * editor made the copy, under another id with the same content. [written] already has the
     * draft's sequences; this carries an edit to every other copy (each keeps its id), and
     * removes a deleted sequence's copies along with the buttons that ran them. A sequence the
     * draft didn't change leaves its copies exactly as they are.
     */
    private fun syncSequenceCopies(
        maps: List<JsonObject>,
        written: JsonObject,
        snapshot: HubConfigSnapshot,
        draft: TouchScreenDraft,
        sequencesJson: JsonArray,
        now: String,
    ): List<JsonObject> {
        val originals = storedSequences(snapshot, draft.activityId)
        if (originals.isEmpty()) return maps
        val saved = sequencesJson.mapNotNull { it as? JsonObject }
            .associateBy { (it["SequenceId"] as? JsonPrimitive)?.intOrNull }
        val edited = HashMap<Int, JsonObject>()
        val removed = HashSet<Int>()
        for ((id, original) in originals) {
            val seq = draft.sequences.firstOrNull { it.sequenceId == id }
            when {
                seq == null -> removed += id
                seq.name.trim().ifBlank { "Sequence" } != original.str("Name").orEmpty().ifBlank { "Sequence" } ||
                    seq.steps != parseSteps(original["Actions"]) -> saved[id]?.let { edited[id] = it }
            }
        }
        if (edited.isEmpty() && removed.isEmpty()) return maps
        // A copy is the same sequence when it has the id, or the content, of one the editor read.
        val idByContent = HashMap<String, Int>()
        for (prefix in SEQUENCE_MAP_ORDER) {
            val map = maps(snapshot).firstOrNull { it.str("ButtonMapIdentifier") == "${prefix}Activity${draft.activityId}" } ?: continue
            for (el in (map["Sequences"] as? JsonArray).orEmpty()) {
                val seq = el as? JsonObject ?: continue
                val id = (seq["SequenceId"] as? JsonPrimitive)?.intOrNull ?: continue
                val source = if (id in originals) id else originals.entries.firstOrNull { sequenceContent(it.value) == sequenceContent(seq) }?.key
                if (source != null) idByContent.putIfAbsent(sequenceContent(seq), source)
            }
        }

        return maps.map { map ->
            if (map === written || map.str("ActivityId-") != draft.activityId) return@map map
            val sequences = (map["Sequences"] as? JsonArray).orEmpty()
            if (sequences.isEmpty()) return@map map
            var changed = false
            val gone = HashSet<Int>()
            val kept = sequences.mapNotNull { el ->
                val seq = el as? JsonObject ?: return@mapNotNull el
                val own = (seq["SequenceId"] as? JsonPrimitive)?.intOrNull ?: return@mapNotNull el
                val source = if (own in originals) own else idByContent[sequenceContent(seq)]
                when {
                    source == null -> el
                    source in removed -> {
                        gone += own
                        changed = true
                        null
                    }
                    source in edited -> {
                        changed = true
                        JsonObject(edited.getValue(source).toMutableMap().apply { put("SequenceId", JsonPrimitive(own)) })
                    }
                    else -> el
                }
            }
            if (!changed) return@map map
            // A button whose press ran a deleted sequence goes with it; a hold or double press is cleared.
            val buttons = (map["Buttons"] as? JsonArray).orEmpty().mapNotNull { el ->
                val button = el as? JsonObject ?: return@mapNotNull el
                if (gone.isEmpty()) return@mapNotNull el
                if (runsSequence(button["ButtonAction"], gone)) return@mapNotNull null
                val clear = listOf("ButtonLongPressAction", "ButtonDoublePressAction").filter { runsSequence(button[it], gone) }
                if (clear.isEmpty()) el
                else JsonObject(button.toMutableMap().apply { clear.forEach { put(it, JsonNull) } })
            }
            JsonObject(
                map.toMutableMap().apply {
                    put("Sequences", JsonArray(kept))
                    put("Buttons", JsonArray(buttons))
                    put("DateModified", JsonPrimitive(now))
                }
            )
        }
    }

    private fun slotOf(button: JsonObject?): Int? =
        (button?.get("MenuItem") as? JsonObject)?.get("IndexInMenu")?.jsonPrimitive?.intOrNull

    private fun sameCommand(a: JsonObject, b: JsonObject): Boolean =
        a.str("__type") == "ButtonCommandAction" && b.str("__type") == "ButtonCommandAction" &&
            a.str("DeviceId-") == b.str("DeviceId-") &&
            a.str("CommandName") == b.str("CommandName") &&
            ((a["FunctionId-"] as? JsonPrimitive)?.intOrNull ?: 0) == ((b["FunctionId-"] as? JsonPrimitive)?.intOrNull ?: 0)

    private fun holdActionFromJson(obj: JsonObject?): SoftHoldAction? {
        if (obj == null) return null
        return when {
            obj.str("__type")?.contains("ButtonCommandAction") == true -> commandStep(obj)?.let(SoftHoldAction::Command)
            obj.str("__type")?.contains("ButtonActivityAction") == true -> obj.str("ActivityId-")?.let(SoftHoldAction::StartActivity)
            obj.str("__type")?.contains("ButtonSequenceAction") == true ->
                (obj["SequenceId"] as? JsonPrimitive)?.intOrNull?.toString()?.let(SoftHoldAction::RunSequence)
            else -> null
        }
    }

    private fun explicitHold(button: SoftButtonDraft): SoftHoldAction? =
        button.longAction ?: button.longPress?.let(SoftHoldAction::Command)

    fun pressModeOf(button: SoftButtonDraft): String {
        val cmd = (button.action as? SoftButtonAction.Command)?.step ?: return "standard"
        val oldAction = (button.original?.get("ButtonAction") as? JsonObject)?.let(::commandStep)
        val oldLongObj = button.original?.get("ButtonLongPressAction") as? JsonObject
        val oldLong = holdActionFromJson(oldLongObj)
        val explicitLong = explicitHold(button)
        if (button.pressMode != null) {
            return when (button.pressMode) {
                "standard" -> "standard"
                "oneShot" -> "oneShot"
                "custom" -> {
                    val lp = explicitLong ?: oldLong
                    if (lp is SoftHoldAction.Command && lp.step == cmd) "oneShot"
                    else if (lp != null || oldLongObj != null) "custom"
                    else "oneShot"
                }
                else -> "standard"
            }
        }
        if (explicitLong != null) {
            return if (explicitLong is SoftHoldAction.Command && explicitLong.step == cmd) "oneShot" else "custom"
        }
        if (oldLong != null && (oldAction == null || oldLong !is SoftHoldAction.Command || oldLong.step != oldAction)) {
            return if (oldLong is SoftHoldAction.Command && oldLong.step == cmd) "oneShot" else "custom"
        }
        if (oldLongObj != null && oldLong == null) return "custom"
        if (oldAction != null && oldAction == cmd) {
            return if (oldLong != null) "oneShot" else "standard"
        }
        return ActivityGraphBuilder.recommendedPressMode(cmd.command)
    }

    fun longActionOf(button: SoftButtonDraft): SoftHoldAction? {
        val cmd = (button.action as? SoftButtonAction.Command)?.step ?: return null
        val oldLong = holdActionFromJson(button.original?.get("ButtonLongPressAction") as? JsonObject)
        return when (pressModeOf(button)) {
            "standard" -> null
            "oneShot" -> SoftHoldAction.Command(cmd)
            "custom" -> explicitHold(button) ?: oldLong
            else -> null
        }
    }

    fun longPressOf(button: SoftButtonDraft): SequenceStep.Command? =
        (longActionOf(button) as? SoftHoldAction.Command)?.step

    private fun explicitLongPressFor(button: SoftButtonDraft, actionJson: JsonObject, sequenceIds: Map<String, Int>): JsonElement? {
        if (button.action !is SoftButtonAction.Command) {
            return if (button.original == null) null else JsonNull
        }
        return when (pressModeOf(button)) {
            "standard" -> if (button.original == null) null else JsonNull
            "oneShot" -> JsonObject(actionJson.toMutableMap().apply { put("EventType", JsonPrimitive(2)) })
            "custom" -> when (val lp = longActionOf(button)) {
                is SoftHoldAction.Command -> JsonObject(stepJson(lp.step, 0).toMutableMap().apply { put("EventType", JsonPrimitive(2)) })
                is SoftHoldAction.StartActivity -> lp.activityId.toIntOrNull()?.let { actId ->
                    JsonObject(
                        mapOf(
                            "__type" to JsonPrimitive("ButtonActivityAction"),
                            "ActivityId-" to JsonPrimitive(actId),
                            "Order" to JsonPrimitive(0),
                            "EventType" to JsonPrimitive(2),
                            "Id" to JsonPrimitive(0),
                        )
                    )
                }
                is SoftHoldAction.RunSequence -> (sequenceIds[lp.sequenceKey] ?: lp.sequenceKey.toIntOrNull())?.let { seqId ->
                    JsonObject(
                        mapOf(
                            "__type" to JsonPrimitive("ButtonSequenceAction"),
                            "SequenceId" to JsonPrimitive(seqId),
                            "Order" to JsonPrimitive(0),
                            "EventType" to JsonPrimitive(2),
                            "Id" to JsonPrimitive(0),
                        )
                    )
                }
                null -> null
            }
            else -> if (button.original == null) null else JsonNull
        }
    }

    /**
     * P11 press modes, as the web editor sets them. A row whose command is
     * unchanged keeps its long press (null: leave it). A new row, or one whose
     * command changed and whose long press was none or a self-long, gets the
     * recommended mode for the new command: a self-long for one-shot commands,
     * else none. A separate long command the owner chose stays.
     */
    private fun longPressFor(original: JsonObject?, action: JsonObject): JsonElement? {
        val oldAction = original?.get("ButtonAction") as? JsonObject
        val oldLong = original?.get("ButtonLongPressAction") as? JsonObject
        val sameSequence = oldAction?.str("__type") == "ButtonSequenceAction" &&
            action.str("__type") == "ButtonSequenceAction" && oldAction.str("SequenceId") == action.str("SequenceId")
        if (original != null && oldAction != null && (oldAction == action || sameCommand(oldAction, action) || sameSequence)) return null
        if (oldLong != null && !(oldAction != null && sameCommand(oldLong, oldAction))) return null
        val oneShot = action.str("__type") == "ButtonCommandAction" &&
            ActivityGraphBuilder.isOneShotCommand(action.str("CommandName"))
        return when {
            oneShot -> JsonObject(action.toMutableMap().apply { put("EventType", JsonPrimitive(2)) })
            original == null -> null
            else -> JsonNull
        }
    }

    private fun stepJson(step: SequenceStep, order: Int, includeHold: Boolean = false): JsonObject = when (step) {
        is SequenceStep.Command -> JsonObject(
            buildMap {
                put("__type", JsonPrimitive("ButtonCommandAction"))
                put("DeviceId-", JsonPrimitive(step.deviceId.toLongOrNull() ?: 0))
                put("CommandName", JsonPrimitive(step.command))
                put("FunctionId-", JsonPrimitive(step.functionId))
                put("Order", JsonPrimitive(order))
                put("EventType", JsonPrimitive(0))
                put("Id", JsonPrimitive(0))
                // Sequence steps only: Duration in ms when held, null for a tap (#248).
                if (includeHold) put("Duration", step.holdMs?.let(::JsonPrimitive) ?: JsonNull)
            }
        )
        is SequenceStep.Delay -> JsonObject(
            mapOf(
                "__type" to JsonPrimitive("ButtonDelayAction"),
                "Duration" to JsonPrimitive(step.seconds),
                "Order" to JsonPrimitive(order),
            )
        )
    }

    /** Field set copied from soft buttons the Logitech cloud wrote on a live hub. */
    private fun blankSoftButton() = JsonObject(
        mapOf(
            "__type" to JsonPrimitive("SoftRemoteButton"),
            "FunctionGroupType" to JsonPrimitive(0),
            "ButtonImageKey" to JsonNull,
            "ImageId-" to JsonPrimitive(0),
            "ButtonState" to JsonPrimitive(1),
            "ButtonImagePath" to JsonNull,
            "ButtonDoublePressAction" to JsonNull,
            "ButtonLongPressAction" to JsonNull,
        )
    )

    /** A new 16417 map reuses the touch surface and remote ids every other activity's map carries. */
    private fun blankMap(all: List<JsonObject>, activityId: Int, alloc: ActivityGraphBuilder.IdAllocator): JsonObject {
        val sibling = all.firstOrNull { it.str("ButtonMapIdentifier")?.startsWith("16417Activity") == true }
            ?: all.firstOrNull { it.str("ButtonMapIdentifier")?.startsWith("16417") == true }
        require(sibling != null) { "This hub has no touch-screen surface to add on-screen buttons to." }
        return JsonObject(
            mapOf(
                "ButtonMapId-" to JsonPrimitive(alloc.allocateMapId()),
                "ActivityId-" to JsonPrimitive(activityId),
                "ButtonMapSurfaceId-" to (sibling["ButtonMapSurfaceId-"] ?: JsonNull),
                "__type" to JsonPrimitive("ActivityButtonMap"),
                "RemoteId-" to (sibling["RemoteId-"] ?: JsonNull),
                "ButtonMapIdentifier" to JsonPrimitive(identifier(activityId.toString())),
                "DateModified" to JsonNull,
                "Sequences" to JsonArray(emptyList()),
                "SurfaceId-" to (sibling["SurfaceId-"] ?: JsonNull),
                "Buttons" to JsonArray(emptyList()),
            )
        )
    }
}
