/* Sequences of an activity: named lists of commands and waits that a button
   or key runs, stored per button map as map.Sequences. Pure (no DOM, no
   network); the Touch editor (touch-screen.js) draws it and touch-model.js
   writes it with the rest of a save.

   A step is { kind: "command", deviceId, command, functionId, holdMs } or
   { kind: "delay", seconds }, the same as the app's SequenceStep and the
   wizard's start and end steps. A held command carries Duration in
   milliseconds (#248) and null for a tap; a wait's Duration is seconds, as
   the hub stores it.

   The engine looks a sequence up in the pressed button's own map only, so
   an activity can hold copies of one sequence in several maps (one per
   remote), sometimes under different ids. An edit goes to every copy, and a
   delete removes every copy and the buttons that ran it. */

import { HOLD_MAX_MS } from "../wizard-model.js";

/** Long names truncate on a remote's screen (the app's limit). */
export const SEQUENCE_NAME_MAX = 24;
export const DELAY_MIN_S = 0.5;
export const DELAY_MAX_S = 30;
export const DELAY_STEP_S = 0.5;

const typeOf = (value) => (value && typeof value.__type === "string" ? value.__type : "");
const sequencesOf = (map) => (Array.isArray(map?.Sequences) ? map.Sequences : []);
const contentOf = (sequence) => JSON.stringify({ ...sequence, SequenceId: null });
const ACTION_FIELDS = ["ButtonAction", "ButtonLongPressAction", "ButtonDoublePressAction"];

function isSequenceAction(action) {
  return typeOf(action).includes("ButtonSequenceAction") && action.SequenceId != null;
}

/** The activity's own maps, in the order given by `identifiers` first. */
function activityMaps(maps, activityId, identifiers = []) {
  const id = String(activityId);
  const mine = (maps ?? []).filter((m) => m && String(m["ActivityId-"]) === id);
  const first = identifiers.map((name) => mine.find((m) => m.ButtonMapIdentifier === name)).filter(Boolean);
  return [...first, ...mine.filter((m) => !first.includes(m))];
}

/**
 * A sequence's Actions as steps, in the order the hub runs them (Order).
 * Null when it holds anything the editor can't show (an unknown step type,
 * a command without a device, a non-numeric Duration): the caller keeps
 * such a sequence exactly as it is.
 */
export function parseSequenceSteps(actions) {
  if (!Array.isArray(actions)) return null;
  const items = actions
    .map((action, index) => ({ action, index }))
    .sort((a, b) => (Number(a.action?.Order) || 0) - (Number(b.action?.Order) || 0) || a.index - b.index);
  const steps = [];
  for (const { action } of items) {
    const type = typeOf(action);
    if (type.includes("ButtonCommandAction")) {
      if (action["DeviceId-"] == null || !action.CommandName) return null;
      let holdMs = null;
      if (action.Duration != null) {
        if (typeof action.Duration !== "number" || !Number.isFinite(action.Duration)) return null;
        holdMs = Math.trunc(action.Duration) > 0 ? Math.trunc(action.Duration) : null;
      }
      steps.push({
        kind: "command",
        deviceId: String(action["DeviceId-"]),
        command: String(action.CommandName),
        functionId: Number(action["FunctionId-"]) || 0,
        holdMs,
        raw: action,
      });
    } else if (type.includes("ButtonDelayAction")) {
      if (typeof action.Duration !== "number" || !Number.isFinite(action.Duration)) return null;
      steps.push({ kind: "delay", seconds: action.Duration, raw: action });
    } else {
      return null;
    }
  }
  return steps;
}

/**
 * Steps in hub form. Order is the list position. A command's Duration is
 * its hold in milliseconds, and null for a tap. A step read from the hub
 * keeps the fields the editor doesn't own.
 */
export function sequenceActionsJson(steps) {
  return (steps ?? []).map((step, order) => {
    if (step.kind === "delay") {
      const kept = typeOf(step.raw).includes("ButtonDelayAction") ? step.raw : {};
      return { ...kept, __type: "ButtonDelayAction", Duration: Number(step.seconds), Order: order };
    }
    const raw = typeOf(step.raw).includes("ButtonCommandAction") ? step.raw : null;
    const holdMs = step.holdMs == null ? null : Math.trunc(Number(step.holdMs));
    return {
      ...(raw ?? {}),
      __type: "ButtonCommandAction",
      "DeviceId-": Number(step.deviceId) || 0,
      CommandName: String(step.command),
      "FunctionId-": Number(step.functionId) || 0,
      Order: order,
      EventType: raw?.EventType ?? 0,
      Id: raw?.Id ?? 0,
      Duration: holdMs != null && holdMs > 0 ? Math.min(holdMs, HOLD_MAX_MS) : null,
    };
  });
}

export function cleanSequenceName(name) {
  return String(name ?? "").replace(/\s+/g, " ").trim().slice(0, SEQUENCE_NAME_MAX);
}

/** One press on a wait's stepper: half-second steps from 0.5 s to 30 s. */
export function steppedDelay(seconds, direction) {
  const next = (Number(seconds) || 0) + (direction < 0 ? -DELAY_STEP_S : DELAY_STEP_S);
  return Math.min(DELAY_MAX_S, Math.max(DELAY_MIN_S, Math.round(next * 2) / 2));
}

export function moveStep(steps, index, direction) {
  const to = index + direction;
  if (index < 0 || to < 0 || index >= steps.length || to >= steps.length) return steps;
  const next = steps.slice();
  [next[index], next[to]] = [next[to], next[index]];
  return next;
}

/** A sequence needs a name and at least one command. */
export function sequenceProblem({ name, steps }) {
  if (!cleanSequenceName(name)) return "A sequence needs a name.";
  if (!(steps ?? []).some((s) => s.kind === "command")) return "A sequence needs at least one command.";
  return "";
}

/**
 * The activity's sequences as an editor draft. `identifiers` are the
 * activity's map names in reading order (the remote being edited first).
 * Each item is one sequence, however many maps hold a copy of it:
 *   key        what rows refer to it by (its id; "new-N" for a new one)
 *   ids        every SequenceId its copies use
 *   steps      null when the editor can't show them (kept as they are)
 */
export function readSequenceDraft(config, activityId, identifiers = []) {
  const maps = activityMaps(config?.mapList?.ButtonMaps, activityId, identifiers);
  const items = [];
  for (const map of maps) {
    for (const sequence of sequencesOf(map)) {
      if (!sequence || sequence.SequenceId == null) continue;
      const id = String(sequence.SequenceId);
      const content = contentOf(sequence);
      const known = items.find((item) => item.ids.includes(id) || item.contents.includes(content));
      if (known) {
        if (!known.ids.includes(id)) known.ids.push(id);
        if (!known.contents.includes(content)) known.contents.push(content);
        continue;
      }
      items.push({
        key: id,
        sequenceId: id,
        ids: [id],
        contents: [content],
        name: String(sequence.Name ?? ""),
        steps: parseSequenceSteps(sequence.Actions),
        stepCount: Array.isArray(sequence.Actions) ? sequence.Actions.length : 0,
        dirty: false,
      });
    }
  }
  return { activityId: String(activityId), items, removed: [], nextKey: 1 };
}

function copyDraft(draft) {
  return {
    ...draft,
    items: draft.items.map((item) => ({ ...item, steps: item.steps ? item.steps.slice() : item.steps })),
    removed: draft.removed.slice(),
  };
}

function cleanSteps(steps) {
  return (steps ?? []).map((step) => (step.kind === "delay"
    ? { kind: "delay", seconds: Number(step.seconds), raw: step.raw ?? null }
    : {
      kind: "command",
      deviceId: String(step.deviceId),
      command: String(step.command),
      functionId: Number(step.functionId) || 0,
      holdMs: step.holdMs == null ? null : Number(step.holdMs),
      raw: step.raw ?? null,
    }));
}

function checked(name, steps) {
  const problem = sequenceProblem({ name, steps });
  if (problem) throw new Error(problem);
  return { name: cleanSequenceName(name), steps: cleanSteps(steps) };
}

/** A new sequence; rows refer to it by the returned draft's last item key. */
export function addSequence(draft, { name, steps }) {
  const next = copyDraft(draft);
  const clean = checked(name, steps);
  next.items.push({
    key: `new-${next.nextKey}`,
    sequenceId: null,
    ids: [],
    contents: [],
    ...clean,
    stepCount: clean.steps.length,
    dirty: true,
  });
  next.nextKey += 1;
  return next;
}

export function updateSequence(draft, key, { name, steps }) {
  const next = copyDraft(draft);
  const item = next.items.find((i) => i.key === key);
  if (!item) throw new Error("That sequence is no longer in this activity.");
  if (!item.steps) throw new Error("This sequence has steps Melodious can't edit. It's kept as it is.");
  Object.assign(item, checked(name, steps), { dirty: true });
  item.stepCount = item.steps.length;
  return next;
}

export function removeSequence(draft, key) {
  const next = copyDraft(draft);
  const item = next.items.find((i) => i.key === key);
  if (!item) return next;
  next.items = next.items.filter((i) => i.key !== key);
  if (item.sequenceId != null) next.removed.push({ ids: item.ids.slice(), contents: item.contents.slice() });
  return next;
}

export function sequencesChanged(draft) {
  return Boolean(draft) && (draft.removed.length > 0 || draft.items.some((item) => item.dirty));
}

/** The sequences a picker offers: { sequenceId, name, steps } as readActivitySequences gives. */
export function sequenceChoices(draft) {
  return (draft?.items ?? []).map((item) => ({
    sequenceId: item.key,
    name: item.name,
    steps: item.steps ?? [],
    stepCount: item.stepCount,
  }));
}

function refersTo(action, ids) {
  return action?.kind === "sequence" && ids.includes(String(action.sequenceId));
}

/**
 * Editor rows (on-screen buttons or hard keys) after a sequence is deleted:
 * a row whose press ran it goes, and a row whose hold ran it goes back to a
 * plain press. `ids` are the deleted sequence's ids (its key included).
 */
export function rowsWithoutSequence(rows, ids) {
  const wanted = ids.map(String);
  return (rows ?? [])
    .filter((row) => !refersTo(row.action, wanted))
    .map((row) => (refersTo(row.longPress, wanted) ? { ...row, pressMode: "standard", longPress: null } : row));
}

/** Editor rows after a sequence is renamed, so they show (and mirror by) the new name. */
export function rowsWithSequenceName(rows, ids, name) {
  const wanted = ids.map(String);
  return (rows ?? []).map((row) => {
    const action = refersTo(row.action, wanted) ? { ...row.action, name } : row.action;
    const longPress = refersTo(row.longPress, wanted) ? { ...row.longPress, name } : row.longPress;
    return action === row.action && longPress === row.longPress ? row : { ...row, action, longPress };
  });
}

/** How many buttons and keys in the activity's saved maps run a sequence, and how many hold actions do. */
export function sequenceUsage(config, activityId, item) {
  let presses = 0;
  let holds = 0;
  for (const map of activityMaps(config?.mapList?.ButtonMaps, activityId)) {
    const mine = copiesIn(map, item).map((s) => String(s.SequenceId));
    if (!mine.length) continue;
    for (const button of Array.isArray(map.Buttons) ? map.Buttons : []) {
      if (isSequenceAction(button?.ButtonAction) && mine.includes(String(button.ButtonAction.SequenceId))) presses += 1;
      else if (["ButtonLongPressAction", "ButtonDoublePressAction"].some((field) =>
        isSequenceAction(button?.[field]) && mine.includes(String(button[field].SequenceId)))) holds += 1;
    }
  }
  return { presses, holds };
}

/* A map's copies of one sequence: the same id, or the same content it had when read. */
function copiesIn(map, { ids = [], contents = [] }) {
  return sequencesOf(map).filter((s) => s && s.SequenceId != null
    && (ids.includes(String(s.SequenceId)) || contents.includes(contentOf(s))));
}

/**
 * Write a sequence draft into `mapList` (already a copy the caller owns).
 * A new sequence goes into `targetMap`, an edited one replaces every copy in
 * the activity's maps (each keeps its own id), and a deleted one leaves
 * every map along with the buttons that ran it; a hold or double press that
 * ran it is cleared. `freshId()` gives an unused SequenceId.
 * Returns a Map from a new sequence's key to the id it was given.
 */
export function applySequenceDraft(mapList, activityId, draft, targetMap, freshId) {
  const keyToId = new Map();
  if (!draft) return keyToId;
  const maps = activityMaps(mapList?.ButtonMaps, activityId);
  if (targetMap && !maps.includes(targetMap)) maps.unshift(targetMap);
  for (const gone of draft.removed) {
    for (const map of maps) {
      const ids = copiesIn(map, gone).map((s) => String(s.SequenceId));
      if (!ids.length) continue;
      map.Sequences = sequencesOf(map).filter((s) => !ids.includes(String(s?.SequenceId)));
      const runs = (action) => isSequenceAction(action) && ids.includes(String(action.SequenceId));
      map.Buttons = (Array.isArray(map.Buttons) ? map.Buttons : []).filter((b) => !runs(b?.ButtonAction));
      for (const button of map.Buttons) {
        for (const field of ACTION_FIELDS) if (runs(button?.[field])) button[field] = null;
      }
    }
  }
  for (const item of draft.items) {
    if (!item.dirty || !item.steps) continue;
    if (item.sequenceId == null) {
      if (!targetMap) throw new Error("There's no button map to keep the new sequence in.");
      const id = freshId();
      if (!Array.isArray(targetMap.Sequences)) targetMap.Sequences = [];
      targetMap.Sequences.push({ SequenceId: Number(id), Name: item.name, Actions: sequenceActionsJson(item.steps) });
      keyToId.set(item.key, String(id));
      continue;
    }
    for (const map of maps) {
      for (const copy of copiesIn(map, item)) {
        copy.Name = item.name;
        copy.Actions = sequenceActionsJson(item.steps);
      }
    }
  }
  return keyToId;
}
