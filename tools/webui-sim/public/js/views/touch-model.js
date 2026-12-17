/* Harmony Touch screen model: an activity's on-screen buttons, hard keys and
   gestures, read from and written back to its 16417Activity<id> map.
   Pure (no DOM, no network).
   The contract is docs/TOUCH_EDITOR.md: slots stay fixed unless the owner
   moves a button, and everything the editor doesn't own (number pad,
   Touch-only actions, sequences, unknown fields, key order) is carried
   through untouched.
   Press modes (P11, proven G3/G4/S1/S3/S5/S6):
   - standard: ButtonAction only (EventType 0), hold repeats (ramp/idempotent).
   - oneShot: ButtonLongPressAction == ButtonAction (EventType 2), fires
     exactly once at release (<600ms) or once at 2nd hold (>=600ms).
   - custom: ButtonLongPressAction is a distinct command (EventType 2). */

import { cloneJsonResource, createAllocator } from "../wizard-model.js";
import {
  GESTURE_KEYS,
  isOneShotCommand,
  recommendedPressMode,
  simulateGestureLookup,
  validateMapList,
} from "./remote-model.js";
import { SCREEN_ICON_MAX } from "./screen-icons.js";
import { applySequenceDraft, readSequenceDraft } from "./sequence-model.js";

export { GESTURE_KEYS, isOneShotCommand, recommendedPressMode, simulateGestureLookup };

/** Long labels truncate on the Touch's screen (the Android editor's limit). */
export const LABEL_MAX = 24;

const NUMPAD_GROUP = 2;
/* Gesture presses: Logitech's gestures, and those tested on the Touch (P26
   S4), use EventType 1. */
const GESTURE_EVENT_TYPE = 1;
const OWNED_ACTIONS = ["ButtonCommandAction", "ButtonSequenceAction", "ButtonActivityAction"];

/** Hard keys the Touch answers (16417 spelling; no number keys, Dvr is DVR). */
export const TOUCH_HARD_KEYS = Object.freeze([
  "Blue", "ChannelDown", "ChannelUp", "DVR", "DirectionDown", "DirectionLeft",
  "DirectionRight", "DirectionUp", "Exit", "FastForward", "Green", "Guide",
  "Info", "Menu", "Pause", "Play", "PrevChannel", "Record", "Red", "Rewind",
  "Select", "Stop", "VolumeDown", "VolumeMute", "VolumeUp", "Yellow",
]);

/** Hard keys a remote without a screen answers in an activity, as Logitech's
    16414 maps name them; its three activity buttons live in its root map,
    not here. hal names every such remote's keys from one table, where the
    "--" and "E" keys either side of 0 are NumberPlus and NumberEnter. */
export const SMART_CONTROL_HARD_KEYS = Object.freeze([
  "Blue", "ChannelDown", "ChannelUp", "DirectionDown", "DirectionLeft",
  "DirectionRight", "DirectionUp", "Dvr", "Exit", "FastForward", "Green",
  "Guide", "Info", "Menu", "Number0", "Number1", "Number2", "Number3",
  "Number4", "Number5", "Number6", "Number7", "Number8", "Number9",
  "NumberEnter", "NumberPlus", "Pause",
  "Play", "PrevChannel", "Record", "Red", "Rewind", "Select", "Stop",
  "VolumeDown", "VolumeMute", "VolumeUp", "Yellow",
]);

/* Each remote answers an activity's keys from its own map, named by its
   EquadID: the engine looks up `<EquadID>Activity<id>` for the remote that
   sent the press, and `<EquadID>Root` when nothing runs or the activity map
   lacks the key (activity.lua buttonPress). The remotes with keys per
   activity are every remote with a screen (16417: Touch, Elite…) and the
   ones without (hal's "Sprite" remotes: 16414 the Smart Control, 16422 and
   16423 the Companion). The on-screen buttons and gestures are the screen
   remote's alone.
   Logitech fills every remote's map with the same keys, so the editor keeps
   them alike: a key edit goes to every remote unless the owner sets it for
   one remote only (an override). */
export const TOUCH_REMOTE = "16417";
export const SMART_CONTROL_REMOTE = "16414";
/** Remotes with keys and no screen; they share one key list and spelling. */
export const NO_SCREEN_REMOTES = Object.freeze(["16414", "16422", "16423"]);
/** Every remote with keys per activity. */
export const KEY_REMOTES = Object.freeze([TOUCH_REMOTE, ...NO_SCREEN_REMOTES]);

export function isScreenRemote(remote = TOUCH_REMOTE) {
  return String(remote) === TOUCH_REMOTE;
}

export function isKeyRemote(remote) {
  return KEY_REMOTES.includes(String(remote));
}

export function hardKeysFor(remote = TOUCH_REMOTE) {
  return isScreenRemote(remote) ? TOUCH_HARD_KEYS : SMART_CONTROL_HARD_KEYS;
}

/** The other remotes with keys that the hub has maps for. */
export function otherRemotes(config, remote = TOUCH_REMOTE) {
  return KEY_REMOTES.filter((r) => r !== String(remote) && hasRemoteMaps(config, r));
}

/** A key's name on `remote` (remotes without a screen spell DVR "Dvr"), or "" when that remote has no such key. */
export function keyOn(remote, key) {
  const name = String(key ?? "");
  const spelled = isScreenRemote(remote)
    ? (name === "Dvr" ? "DVR" : name)
    : (name === "DVR" ? "Dvr" : name);
  return hardKeysFor(remote).includes(spelled) ? spelled : "";
}

/* What a button's action does, ignoring map-specific ids for mirroring. */
function actionKeyShape(action) {
  if (!action) return null;
  if (action.kind === "command") return ["command", String(action.deviceId), String(action.command)];
  if (action.kind === "activity") return ["activity", String(action.activityId)];
  if (action.kind === "sequence") return ["sequence", String(action.name || action.sequenceId)];
  return ["other", String(action.type ?? action.kind ?? "")];
}

/* What a hard-key row does on press, hold and double press, ignoring ids. */
function keyShape(row) {
  if (!row) return null;
  const action = row.action;
  if (action?.kind !== "command" && action?.kind !== "sequence" && action?.kind !== "activity") {
    return ["other", action?.type ?? action?.kind ?? ""];
  }
  const double = row.doublePress
    ? [row.doublePress.__type ?? "", String(row.doublePress["DeviceId-"] ?? ""), row.doublePress.CommandName ?? null, row.doublePress.SequenceId ?? null]
    : null;
  const mode = row.pressMode ?? "standard";
  return [actionKeyShape(action), mode, mode === "custom" ? actionKeyShape(row.longPress) : null, double];
}

/** Whether two hard-key rows (one per remote) do the same thing; two missing keys match. */
export function sameKey(a, b) {
  return JSON.stringify(keyShape(a)) === JSON.stringify(keyShape(b));
}

/** Whether two lists of hard-key rows differ in what any key does. */
export function keyRowsChanged(before, after) {
  const shape = (rows) => JSON.stringify((rows ?? []).map((r) => [r.buttonKey, keyShape(r)]).sort());
  return shape(before) !== shape(after);
}

export function touchMapIdentifier(activityId, remote = TOUCH_REMOTE) {
  return `${remote}Activity${activityId}`;
}

const mapsOf = (config) => config?.mapList?.ButtonMaps ?? [];
const typeOf = (value) => (value && typeof value.__type === "string" ? value.__type : "");

function touchMap(config, activityId, remote = TOUCH_REMOTE) {
  const identifier = touchMapIdentifier(activityId, remote);
  return mapsOf(config).find((m) => m?.ButtonMapIdentifier === identifier) ?? null;
}

/* The map a new one copies its surface and remote ids from: another
   activity's map for the same remote first, then any map of that remote. */
function siblingMap(config, remote = TOUCH_REMOTE) {
  const maps = mapsOf(config);
  return maps.find((m) => String(m?.ButtonMapIdentifier ?? "").startsWith(`${remote}Activity`))
    ?? maps.find((m) => String(m?.ButtonMapIdentifier ?? "").startsWith(remote))
    ?? null;
}

/** Whether the hub has any map for this remote to model a new one on. */
export function hasRemoteMaps(config, remote = TOUCH_REMOTE) {
  return Boolean(siblingMap(config, remote));
}

function isScreenButton(button) {
  return typeOf(button) === "SoftRemoteButton" && button.FunctionGroupType !== NUMPAD_GROUP;
}

function isHardButton(button) {
  return typeOf(button) === "HardRemoteButton";
}

function isGestureButton(button) {
  return typeOf(button) === "GestureRemoteButton";
}

/** What a button's press does, in the editor's terms. */
export function describeAction(action, map) {
  const type = typeOf(action);
  if (type.includes("ButtonCommandAction")) {
    return {
      kind: "command",
      deviceId: String(action["DeviceId-"]),
      command: String(action.CommandName ?? ""),
      functionId: action["FunctionId-"] ?? 0,
    };
  }
  if (type.includes("ButtonSequenceAction")) {
    const sequence = (Array.isArray(map?.Sequences) ? map.Sequences : [])
      .find((s) => String(s?.SequenceId) === String(action.SequenceId));
    return { kind: "sequence", sequenceId: String(action.SequenceId), name: String(sequence?.Name ?? "") };
  }
  if (type.includes("ButtonActivityAction")) {
    return { kind: "activity", activityId: String(action["ActivityId-"]) };
  }
  return { kind: "touch", type };
}

function describeCommandAction(action) {
  if (!action || !typeOf(action).includes("ButtonCommandAction")) return null;
  if (action["DeviceId-"] == null || !action.CommandName) return null;
  return {
    kind: "command",
    deviceId: String(action["DeviceId-"]),
    command: String(action.CommandName ?? ""),
    functionId: action["FunctionId-"] ?? 0,
  };
}

function describeLongAction(action, map) {
  if (!action || typeof action !== "object") return null;
  const type = typeOf(action);
  if (type.includes("ButtonCommandAction")) return describeCommandAction(action);
  if (type.includes("ButtonActivityAction")) {
    if (action["ActivityId-"] == null) return null;
    return { kind: "activity", activityId: String(action["ActivityId-"]) };
  }
  if (type.includes("ButtonSequenceAction")) {
    if (action.SequenceId == null) return null;
    return describeAction(action, map);
  }
  return null;
}

function normalizeLongAction(longAction) {
  if (!longAction || typeof longAction !== "object") return null;
  if (longAction.kind === "activity") {
    if (longAction.activityId == null || String(longAction.activityId) === "") {
      throw new Error("A long-press activity needs an activity.");
    }
    return { kind: "activity", activityId: String(longAction.activityId) };
  }
  if (longAction.kind === "sequence") {
    if (longAction.sequenceId == null || String(longAction.sequenceId) === "") {
      throw new Error("A long-press sequence needs a sequence.");
    }
    return { kind: "sequence", sequenceId: String(longAction.sequenceId), name: String(longAction.name ?? "") };
  }
  if (!longAction.deviceId || !longAction.command) {
    throw new Error("A long-press action needs a command, activity, or sequence.");
  }
  return {
    kind: "command",
    deviceId: String(longAction.deviceId),
    command: String(longAction.command),
    functionId: longAction.functionId ?? 0,
  };
}

function owns(button) {
  return OWNED_ACTIONS.some((t) => typeOf(button.ButtonAction).includes(t));
}

function sameCommandValue(a, b) {
  if (!a || !b || a.kind !== "command" || b.kind !== "command") return false;
  return String(a.deviceId) === String(b.deviceId)
    && String(a.command) === String(b.command)
    && String(a.functionId ?? 0) === String(b.functionId ?? 0);
}

function sameButtonAction(action, wanted) {
  return typeOf(action).includes("ButtonCommandAction")
    && String(action["DeviceId-"]) === String(wanted.deviceId)
    && String(action.CommandName) === String(wanted.command)
    && String(action["FunctionId-"] ?? 0) === String(wanted.functionId ?? 0);
}

/** Derive press mode from stored actions. Missing mode (old drafts) is undefined. */
function pressModeFromActions(shortAction, longAction, map) {
  const shortCmd = describeCommandAction(shortAction);
  const longDesc = describeLongAction(longAction, map);
  // An unowned long action (e.g. ButtonHomeControlAction) is custom with no
  // longPress, so saving leaves it as it is.
  if (!longDesc) return longAction && typeof longAction === "object" ? "custom" : "standard";
  if (shortCmd && longDesc.kind === "command" && sameCommandValue(shortCmd, longDesc)) return "oneShot";
  return "custom";
}

/**
 * The activity's screen as an editor draft. `rows` are its on-screen
 * buttons in slot order; rows with `locked` (Touch-only actions such as
 * the number-pad toggle) keep their slot and can't be changed here.
 * Each editable row carries `pressMode` ('standard'|'oneShot'|'custom')
 * and `longPress` (command/activity/sequence for custom, same-as-short for oneShot).
 */
export function readTouchScreen(config, activityId) {
  const id = String(activityId);
  const map = touchMap(config, id);
  const buttons = Array.isArray(map?.Buttons) ? map.Buttons : [];
  const rows = buttons
    .filter(isScreenButton)
    .map((button) => {
      const action = describeAction(button.ButtonAction, map);
      const locked = !owns(button);
      let pressMode;
      let longPress = null;
      if (!locked && action.kind === "command") {
        pressMode = pressModeFromActions(button.ButtonAction, button.ButtonLongPressAction, map);
        if (pressMode === "custom") {
          longPress = describeLongAction(button.ButtonLongPressAction, map);
        } else if (pressMode === "oneShot") {
          longPress = { ...action };
        }
      } else if (!locked) {
        pressMode = button.ButtonLongPressAction ? "custom" : "standard";
        longPress = describeLongAction(button.ButtonLongPressAction, map);
      }
      return {
        key: `b${button.ButtonId}`,
        buttonId: button.ButtonId,
        slot: button.MenuItem?.IndexInMenu,
        label: String(button.TextOnRemote ?? ""),
        action,
        pressMode,
        longPress,
        doublePress: button.ButtonDoublePressAction ?? null,
        locked,
      };
    })
    .sort((a, b) => a.slot - b.slot);
  return {
    activityId: id,
    exists: Boolean(map),
    canCreate: Boolean(map || siblingMap(config)),
    rows,
    kept: {
      numberPad: buttons.filter((b) => typeOf(b) === "SoftRemoteButton" && b.FunctionGroupType === NUMPAD_GROUP).length,
      hardButtons: buttons.filter((b) => typeOf(b) === "HardRemoteButton").length,
      gestures: buttons.filter((b) => typeOf(b) === "GestureRemoteButton").length,
      sequences: Array.isArray(map?.Sequences) ? map.Sequences.length : 0,
    },
    base: JSON.stringify(map),
    nextKey: 1,
  };
}

/* -- Edits: each returns a new draft --------------------------------------- */

function copy(draft) {
  return {
    ...draft,
    rows: draft.rows.map((r) => ({
      ...r,
      action: { ...r.action },
      longPress: r.longPress ? { ...r.longPress } : null,
    })),
  };
}

function editable(draft, key) {
  const row = draft.rows.find((r) => r.key === key);
  if (!row) throw new Error("That button is no longer on this screen.");
  if (row.locked) throw new Error("That button is handled by the remote itself and can't be changed here.");
  return row;
}

export function cleanLabel(label) {
  return String(label ?? "").replace(/\s+/g, " ").trim().slice(0, LABEL_MAX);
}

/** The lowest slot no on-screen button uses (the number pad is separate). */
export function freeSlot(rows) {
  const used = new Set(rows.map((r) => r.slot));
  let slot = 0;
  while (used.has(slot)) slot += 1;
  return slot;
}

export function setLabel(draft, key, label) {
  const next = copy(draft);
  const text = cleanLabel(label);
  if (!text) throw new Error("A button needs a label.");
  editable(next, key).label = text;
  return next;
}

function applyCommandWithMode(row, deviceId, command, functionId) {
  const action = {
    kind: "command",
    deviceId: String(deviceId),
    command: String(command),
    functionId: functionId ?? 0,
  };
  // Auto-select press mode: one-shot toggles default to self-long.
  if (row.pressMode === "custom") {
    row.action = action;
    // Keep the custom long as-is; if it now equals short, collapse to oneShot.
    if (row.longPress && sameCommandValue(row.longPress, action)) {
      row.pressMode = "oneShot";
    }
  } else if (isOneShotCommand(command)) {
    row.action = action;
    row.pressMode = "oneShot";
    row.longPress = { ...action };
  } else {
    row.action = action;
    row.pressMode = "standard";
    row.longPress = null;
  }
}

/**
 * What a key keeps of its hold when its press becomes `pick` (#548): a
 * separate hold (a command, an activity or a sequence of its own) stays, so
 * choosing another press never silently removes it; `kept` says so, for the
 * editor to tell the owner. A hold that is the new press itself is one-shot.
 * Any other key gets the command's recommended mode, as before. `command` is
 * the full command (a plugin command carries its own press mode), by default
 * the picked command's name.
 */
export function holdAfterPressChange({ pressMode, longPress }, pick, command = pick.command) {
  if (pressMode === "custom" && longPress) {
    const press = { kind: "command", deviceId: String(pick.deviceId), command: String(pick.command), functionId: pick.functionId ?? 0 };
    if (sameCommandValue(longPress, press)) return { pressMode: "oneShot", longPress: { ...press }, kept: false };
    return { pressMode: "custom", longPress, kept: true };
  }
  if (isOneShotCommand(command)) {
    return {
      pressMode: "oneShot",
      longPress: { kind: "command", deviceId: String(pick.deviceId), command: String(pick.command), functionId: pick.functionId ?? 0 },
      kept: false,
    };
  }
  return { pressMode: "standard", longPress: null, kept: false };
}

/**
 * What a key keeps of its hold when its press mode becomes `mode` (#629):
 * choosing Standard or One-shot never silently removes a separate hold
 * (a command, activity or sequence of its own), so the key stays custom
 * and `kept` says so, as in holdAfterPressChange. A hold that is the press
 * itself is one-shot, not a separate hold.
 */
export function holdAfterModeChange({ longPress }, mode, pick) {
  if (mode !== "standard" && mode !== "oneShot" && mode !== "custom") throw new Error(`Unknown press mode ${mode}.`);
  if (mode === "custom") return { pressMode: "custom", longPress: longPress ?? null, kept: false };
  const selfLong = Boolean(longPress?.kind === "command" && pick?.kind === "command" && sameCommandValue(longPress, pick));
  if (longPress && !selfLong) return { pressMode: "custom", longPress, kept: true };
  if (mode === "oneShot") {
    if (pick?.kind !== "command") return { pressMode: "standard", longPress: null, kept: false };
    return {
      pressMode: "oneShot",
      longPress: { kind: "command", deviceId: String(pick.deviceId), command: String(pick.command), functionId: pick.functionId ?? 0 },
      kept: false,
    };
  }
  return { pressMode: "standard", longPress: null, kept: false };
}

export function setCommand(draft, key, { deviceId, command, functionId }) {
  const next = copy(draft);
  const row = editable(next, key);
  if (row.action.kind !== "command" && row.locked !== true) {
    // Switching a sequence/activity button to a command resets press mode,
    // except for a hold of its own, which stays (#548).
    row.action = { kind: "command", deviceId: String(deviceId), command: String(command), functionId: functionId ?? 0 };
    const held = holdAfterPressChange(row, row.action);
    row.pressMode = held.pressMode;
    row.longPress = held.longPress;
    return next;
  }
  applyCommandWithMode(row, deviceId, command, functionId);
  return next;
}

/** Set the icon the remote draws for a button (ButtonAction.FunctionId-,
 *  #310). The long press shows the same icon when it runs the same command. */
export function setIcon(draft, key, functionId) {
  const next = copy(draft);
  const row = editable(next, key);
  if (row.action.kind !== "command") throw new Error("An icon needs a device command first.");
  const id = Math.max(0, Math.min(SCREEN_ICON_MAX, Math.floor(Number(functionId) || 0)));
  row.action.functionId = id;
  if (row.longPress?.kind === "command"
    && String(row.longPress.deviceId) === String(row.action.deviceId)
    && String(row.longPress.command) === String(row.action.command)) {
    row.longPress.functionId = id;
  }
  return next;
}

/** Set press mode: 'standard' (repeats), 'oneShot' (self-long), 'custom' (separate long).
 *  A sequence press takes standard/custom only; one-shot folds back to standard. */
export function setPressMode(draft, key, mode, longAction) {
  const next = copy(draft);
  const row = editable(next, key);
  if (row.action.kind === "sequence") {
    if (mode === "custom") {
      row.pressMode = "custom";
      row.longPress = normalizeLongAction(longAction);
    } else {
      row.pressMode = "standard";
      row.longPress = null;
    }
    return next;
  }
  if (row.action.kind !== "command") throw new Error("Press mode needs a device command first.");
  if (mode === "standard") {
    row.pressMode = "standard";
    row.longPress = null;
  } else if (mode === "oneShot") {
    row.pressMode = "oneShot";
    row.longPress = { ...row.action };
  } else if (mode === "custom") {
    row.pressMode = "custom";
    row.longPress = normalizeLongAction(longAction);
  } else {
    throw new Error(`Unknown press mode ${mode}.`);
  }
  return next;
}

/** Make the button run a sequence on press (#465). A custom hold already
 *  chosen stays; anything else goes back to standard (a sequence press has
 *  no one-shot self-long). */
export function setSequence(draft, key, { sequenceId, name }) {
  if (sequenceId == null || String(sequenceId) === "") throw new Error("A sequence button needs a sequence.");
  const next = copy(draft);
  const row = editable(next, key);
  row.action = { kind: "sequence", sequenceId: String(sequenceId), name: String(name ?? "") };
  if (row.pressMode !== "custom") {
    row.pressMode = "standard";
    row.longPress = null;
  }
  return next;
}

/** Set a distinct long-press action (command, activity, or sequence). */
export function setLongAction(draft, key, longAction) {
  const next = copy(draft);
  const row = editable(next, key);
  if (row.action.kind !== "command" && row.action.kind !== "sequence") throw new Error("Press mode needs a device command first.");
  const long = normalizeLongAction(longAction);
  if (long.kind === "command" && sameCommandValue(long, row.action)) {
    row.pressMode = "oneShot";
  } else {
    row.pressMode = "custom";
  }
  row.longPress = long;
  return next;
}

/** Set a distinct long-press command (implies custom mode, or oneShot when equal). */
export function setLongCommand(draft, key, { deviceId, command, functionId }) {
  return setLongAction(draft, key, { kind: "command", deviceId, command, functionId });
}

/** Clear a custom long-press back to standard (hold repeats). */
export function clearLongCommand(draft, key) {
  return setPressMode(draft, key, "standard");
}

/** A new button sending one command, in the lowest free slot.
 *  One-shot commands default to self-long (P11). A sequence press
 *  ({ kind: "sequence", sequenceId, name }) runs the sequence instead;
 *  it has no one-shot self-long, only standard or a custom hold (#465). */
export function addButton(draft, { label, deviceId, command, functionId, pressMode, longPress, kind, sequenceId, name }) {
  const text = cleanLabel(label);
  if (!text) throw new Error("A button needs a label.");
  const next = copy(draft);
  if (kind === "sequence" || (sequenceId != null && command == null)) {
    if (sequenceId == null || String(sequenceId) === "") throw new Error("A sequence button needs a sequence.");
    const seqAction = { kind: "sequence", sequenceId: String(sequenceId), name: String(name ?? "") };
    const seqMode = pressMode === "custom" && longPress ? "custom" : "standard";
    next.rows.push({
      key: `n${next.nextKey}`,
      buttonId: null,
      slot: freeSlot(next.rows),
      label: text,
      action: seqAction,
      pressMode: seqMode,
      longPress: seqMode === "custom" ? normalizeLongAction(longPress) : null,
      doublePress: null,
      locked: false,
    });
    next.nextKey += 1;
    next.rows.sort((a, b) => a.slot - b.slot);
    return next;
  }
  const action = { kind: "command", deviceId: String(deviceId), command: String(command), functionId: functionId ?? 0 };
  let mode = pressMode ?? recommendedPressMode(command);
  let long = null;
  if (mode === "oneShot") long = { ...action };
  else if (mode === "custom" && longPress) {
    long = normalizeLongAction(longPress);
    if (long.kind === "command" && sameCommandValue(long, action)) mode = "oneShot";
  } else if (mode === "custom") {
    // Custom without a long is just one-shot to the same command.
    mode = "oneShot";
    long = { ...action };
  }
  next.rows.push({
    key: `n${next.nextKey}`,
    buttonId: null,
    slot: freeSlot(next.rows),
    label: text,
    action,
    pressMode: mode,
    longPress: long,
    doublePress: null,
    locked: false,
  });
  next.nextKey += 1;
  next.rows.sort((a, b) => a.slot - b.slot);
  return next;
}

/** Removing a button leaves its slot empty; no other button moves. */
export function removeButton(draft, key) {
  editable(draft, key);
  const next = copy(draft);
  next.rows = next.rows.filter((r) => r.key !== key);
  return next;
}

/** The nearest button the owner can move, `step` (-1 or 1) away in slot order. */
export function neighbourOf(draft, key, step) {
  const at = draft.rows.findIndex((r) => r.key === key);
  if (at < 0 || draft.rows[at].locked) return null;
  for (let i = at + step; i >= 0 && i < draft.rows.length; i += step) {
    if (!draft.rows[i].locked) return draft.rows[i];
  }
  return null;
}

/** Explicit reorder: the button and its movable neighbour swap slots.
 *  If a pre-existing Logitech import gave both the same slot, separate them
 *  onto the nearest free slot in the direction of the move. */
export function moveButton(draft, key, step) {
  const other = neighbourOf(draft, key, step);
  if (!other) return draft;
  const next = copy(draft);
  const row = next.rows.find((r) => r.key === key);
  const swap = next.rows.find((r) => r.key === other.key);
  if (row.slot === swap.slot) {
    const used = new Set(next.rows.map((r) => r.slot));
    const freeAfter = (start) => {
      let slot = start + 1;
      while (used.has(slot)) slot += 1;
      return slot;
    };
    if (step > 0) {
      row.slot = freeAfter(swap.slot);
    } else {
      const swapIndex = next.rows.indexOf(swap);
      const prevSlot = swapIndex > 0 ? next.rows[swapIndex - 1].slot : -1;
      if (swap.slot - 1 > prevSlot && !used.has(swap.slot - 1)) {
        row.slot = swap.slot - 1;
      } else {
        swap.slot = freeAfter(row.slot);
      }
    }
  } else {
    [row.slot, swap.slot] = [swap.slot, row.slot];
  }
  next.rows.sort((a, b) => a.slot - b.slot);
  return next;
}

/** Whether the draft differs from the screen it was read from. */
export function isChanged(config, draft) {
  const before = readTouchScreen(config, draft.activityId).rows;
  return JSON.stringify(before.map(rowShape)) !== JSON.stringify(draft.rows.map(rowShape));
}

function rowShape({ buttonId, slot, label, action, pressMode, longPress }) {
  // Old drafts without pressMode compare equal to a standard row with no long.
  return { buttonId, slot, label, action, pressMode: pressMode ?? "standard", longPress: longPress ?? null };
}

/* New buttons get their ids on save, so compare what the screen shows. */
function screenShape({ slot, label, action, pressMode, longPress }) {
  return { slot, label, action, pressMode: pressMode ?? "standard", longPress: longPress ?? null };
}

/**
 * After a save the hub didn't confirm, what the hub has now:
 * "saved" (the draft is on the hub), "unchanged" (the screen is as the
 * draft found it) or "changed" (something else). A save can land even when
 * the hub reports a failure, so the editor asks rather than assumes.
 */
export function saveOutcome(config, draft) {
  if (JSON.stringify(touchMap(config, draft.activityId)) === draft.base) return "unchanged";
  const now = readTouchScreen(config, draft.activityId).rows.map(screenShape);
  return JSON.stringify(now) === JSON.stringify(draft.rows.map(screenShape)) ? "saved" : "changed";
}

/* A map's buttons as the remote sees them: ButtonIds and the date left out,
   button order ignored. */
function controlsShape(map) {
  return (Array.isArray(map?.Buttons) ? map.Buttons : [])
    .map((button) => {
      const { ButtonId, ...rest } = button ?? {};
      void ButtonId;
      return JSON.stringify(rest);
    })
    .sort();
}

/**
 * saveOutcome for a save of on-screen buttons, hard keys and gestures
 * together: `base` is the map text the editor read, `mapList` what it sent.
 */
export function controlsSaveOutcome(config, activityId, base, mapList, { remote = TOUCH_REMOTE, twins = [] } = {}) {
  // `twins` ([{ remote, base }]) are the other remotes' maps the save wrote keys to as well.
  const checks = [{ remote, base }, ...twins];
  const now = checks.map((c) => touchMap(config, String(activityId), c.remote));
  if (checks.every((c, i) => JSON.stringify(now[i]) === c.base)) return "unchanged";
  const sent = (r) => (mapList?.ButtonMaps ?? []).find((m) => m?.ButtonMapIdentifier === touchMapIdentifier(activityId, r));
  return checks.every((c, i) => JSON.stringify(controlsShape(now[i])) === JSON.stringify(controlsShape(sent(c.remote))))
    ? "saved"
    : "changed";
}

/* -- Hard keys (the activity map's hard buttons, for the Touch or the Smart
      Control; the wizard mirrors 16414 onto 16417) --------------------------- */

export function readHardKeys(config, activityId, { remote = TOUCH_REMOTE } = {}) {
  const id = String(activityId);
  const map = touchMap(config, id, remote);
  const buttons = Array.isArray(map?.Buttons) ? map.Buttons : [];
  const roleIds = new Set(
    (config?.activityList?.Activities ?? [])
      .find((a) => String(a?.["Id-"]) === id)?.Roles
      ?.map((r) => String(r?.["DeviceId-"])) ?? [],
  );
  const rows = buttons
    .filter(isHardButton)
    .map((button) => {
      // A press can send a command or run a sequence (Logitech's own maps
      // carry ButtonSequenceAction presses on hard keys, EventType 1).
      const cmdAction = describeCommandAction(button.ButtonAction);
      const action = cmdAction
        ?? (typeOf(button.ButtonAction).includes("ButtonSequenceAction")
          ? describeAction(button.ButtonAction, map)
          : null);
      let pressMode;
      if (action?.kind === "command") {
        pressMode = pressModeFromActions(button.ButtonAction, button.ButtonLongPressAction, map);
      } else if (action?.kind === "sequence") {
        pressMode = button.ButtonLongPressAction ? "custom" : "standard";
      } else {
        pressMode = undefined;
      }
      const described = describeLongAction(button.ButtonLongPressAction, map);
      let longPress = described;
      if (pressMode === "oneShot" && cmdAction) longPress = { ...cmdAction };
      if (pressMode === "standard") longPress = null;
      const pressType = typeOf(button.ButtonAction);
      return {
        key: String(button.ButtonKey ?? ""),
        buttonId: button.ButtonId,
        buttonKey: String(button.ButtonKey ?? ""),
        // A press the editor doesn't own still says what it is (an activity)
        // or that there is none (type ""); the key stays as it is.
        action: action ?? (pressType.includes("ButtonActivityAction")
          ? describeAction(button.ButtonAction, map)
          : { kind: "touch", type: pressType }),
        pressMode,
        longPress,
        // A hold or double press the editor can't show as a command, an
        // activity or a sequence: listed as set, never as nothing (#548).
        holdOther: Boolean(button.ButtonLongPressAction) && !described,
        doublePress: button.ButtonDoublePressAction ?? null,
        doubleDesc: describeLongAction(button.ButtonDoublePressAction, map),
        extra: cmdAction ? !roleIds.has(String(cmdAction.deviceId)) : false,
        locked: !action,
      };
    })
    .sort((a, b) => String(a.buttonKey).localeCompare(String(b.buttonKey)));
  return { activityId: id, exists: Boolean(map), rows, base: JSON.stringify(map) };
}

/**
 * Everything a hard key does, one line each, for any list that shows keys
 * (#548): the press, the hold (or one-shot) and the double press. A key with
 * no press but a hold says "No press", so its hold is never hidden. `names`
 * gives { device(id), activity(id) } their display names.
 */
export function keyAssignments(row, names) {
  const press = row?.action;
  const describe = (action) => {
    if (action?.kind === "command") return String(action.command ?? "");
    if (action?.kind === "activity") return `Starts ${names.activity(action.activityId)}`;
    if (action?.kind === "sequence") return action.name ? `Runs “${action.name}”` : "Runs a sequence";
    return "set another way";
  };
  const lines = [];
  if (press?.kind === "command") lines.push(`${names.device(press.deviceId)} · ${press.command}`);
  else if (press?.kind === "sequence") lines.push(press.name ? `Runs the sequence “${press.name}”` : "Runs a sequence");
  else if (press?.kind === "activity") lines.push(`Starts ${names.activity(press.activityId)}`);
  else if (press?.type) lines.push("Set another way");
  else lines.push("No press");
  if (row?.pressMode === "oneShot") lines.push("One-shot");
  else if (row?.longPress) lines.push(`Hold: ${describe(row.longPress)}`);
  else if (row?.holdOther) lines.push("Hold: set another way");
  if (row?.doubleDesc) lines.push(`Double press: ${describe(row.doubleDesc)}`);
  else if (row?.doublePress) lines.push("Double press: set another way");
  return lines;
}

/** Sequences available in an activity, reading the target remote's map first
    and falling back to sibling maps of the same activity (e.g. 16417 sequences
    when editing 16414/16422 hard keys). */
export function readActivitySequences(config, activityId, { remote = TOUCH_REMOTE } = {}) {
  const id = String(activityId);
  const order = [remote, ...KEY_REMOTES.filter((r) => r !== String(remote))];
  const seenIds = new Set();
  const seenContent = new Set();
  const out = [];
  for (const r of order) {
    const map = touchMap(config, id, r);
    const list = Array.isArray(map?.Sequences) ? map.Sequences : [];
    for (const s of list) {
      if (!s || s.SequenceId == null) continue;
      const seqId = String(s.SequenceId);
      const content = sequenceContent(s);
      if (seenIds.has(seqId) || seenContent.has(content)) continue;
      seenIds.add(seqId);
      seenContent.add(content);
      out.push({
        sequenceId: seqId,
        name: String(s.Name ?? ""),
        steps: Array.isArray(s.Actions) ? s.Actions : [],
      });
    }
  }
  return out;
}

/** The activity's sequences as an editor draft (sequence-model.js), the
    edited remote's map read first. */
export function readActivitySequenceDraft(config, activityId, { remote = TOUCH_REMOTE } = {}) {
  const order = [remote, ...KEY_REMOTES.filter((r) => r !== String(remote))];
  return readSequenceDraft(config, activityId, order.map((r) => touchMapIdentifier(activityId, r)));
}

export function hardKeyIsExtra(config, activityId, deviceId) {
  const roles = (config?.activityList?.Activities ?? [])
    .find((a) => String(a?.["Id-"]) === String(activityId))?.Roles ?? [];
  const ids = new Set(roles.map((r) => String(r?.["DeviceId-"])));
  return !ids.has(String(deviceId));
}

/* -- Gestures (GestureRemoteButton in 16417Activity) -------------------------- */

export function readGestures(config, activityId) {
  const id = String(activityId);
  const map = touchMap(config, id);
  const buttons = Array.isArray(map?.Buttons) ? map.Buttons : [];
  const rows = buttons
    .filter(isGestureButton)
    .map((button) => ({
      key: String(button.ButtonKey ?? ""),
      gestureKey: String(button.ButtonKey ?? ""),
      buttonId: button.ButtonId,
      action: describeCommandAction(button.ButtonAction) ?? describeAction(button.ButtonAction, map),
      longPress: describeCommandAction(button.ButtonLongPressAction),
      doublePress: button.ButtonDoublePressAction ?? null,
      rawLong: button.ButtonLongPressAction ?? null,
      rawDouble: button.ButtonDoublePressAction ?? null,
    }))
    .sort((a, b) => GESTURE_KEYS.indexOf(a.gestureKey) - GESTURE_KEYS.indexOf(b.gestureKey));
  return { activityId: id, exists: Boolean(map), rows, base: JSON.stringify(map) };
}

export function gestureSimulation(config, activityId, gestureKey) {
  return simulateGestureLookup(config?.mapList, activityId, gestureKey);
}

/* -- Writing the MapList ------------------------------------------------------ */

function harmonyDate(now) {
  return `/Date(${now}+0000)/`;
}

/* Logitech's key order for an on-screen command action. */
function commandAction({ deviceId, command, functionId }, eventType = 0) {
  return {
    "DeviceId-": Number(deviceId),
    __type: "ButtonCommandAction",
    "FunctionId-": Number(functionId) || 0,
    Order: 0,
    CommandName: command,
    EventType: eventType,
    Id: 0,
  };
}

function sameCommand(action, wanted) {
  return typeOf(action).includes("ButtonCommandAction")
    && String(action["DeviceId-"]) === wanted.deviceId
    && String(action.CommandName) === wanted.command
    && String(action["FunctionId-"] ?? 0) === String(wanted.functionId ?? 0);
}

const sequencesOf = (map) => (Array.isArray(map?.Sequences) ? map.Sequences : []);
const sequenceContent = (sequence) => JSON.stringify({ ...sequence, SequenceId: null });

function freshSequenceId(mapList, alloc) {
  const used = new Set((mapList?.ButtonMaps ?? []).flatMap(sequencesOf).map((s) => String(s?.SequenceId)));
  let id = alloc.id();
  while (used.has(String(id))) id = alloc.id();
  return id;
}

/* Sequences are read from the map list being built, not the hub's: it holds
   the same sequences plus this save's own edits, so a key on another remote
   takes a new or edited sequence as it will be saved. `keyToId` gives the id
   a sequence created in this save was written under. */
function sequenceIdResolver(config, mapList, map, alloc, activityId, keyToId = new Map()) {
  const own = new Set(sequencesOf(map).map((s) => String(s.SequenceId)));
  const built = { mapList };
  const candidates = [
    ...KEY_REMOTES.map((r) => touchMap(built, activityId, r)).filter(Boolean),
    ...mapsOf(built),
  ];
  return (sequenceId) => {
    const id = keyToId.get(String(sequenceId)) ?? String(sequenceId);
    if (own.has(id)) return id;
    let source = null;
    for (const m of candidates) {
      source = sequencesOf(m).find((s) => String(s?.SequenceId) === id);
      if (source) break;
    }
    if (!source) throw new Error("That sequence isn't on the hub any more.");
    const copy = sequencesOf(map).find((s) => sequenceContent(s) === sequenceContent(source));
    if (copy) return String(copy.SequenceId);
    const copyId = freshSequenceId(mapList, alloc);
    if (!Array.isArray(map.Sequences)) map.Sequences = [];
    map.Sequences.push({ ...structuredClone(source), SequenceId: copyId });
    own.add(String(copyId));
    return String(copyId);
  };
}

function sameLongAction(existing, wanted, map) {
  if (!existing || !wanted) return false;
  const desc = describeLongAction(existing, map);
  if (!desc || desc.kind !== wanted.kind) return false;
  if (desc.kind === "command") {
    return existing.EventType === 2 && sameCommandValue(desc, wanted);
  }
  if (desc.kind === "activity") return desc.activityId === String(wanted.activityId);
  if (desc.kind === "sequence") return desc.sequenceId === String(wanted.sequenceId);
  return false;
}

function longActionFor(row, sequenceIdIn, existingLong, map) {
  if (row.pressMode == null) return undefined; // old draft: leave hub value alone
  if (row.pressMode === "standard") return null;
  if (row.pressMode === "oneShot") {
    // One-shot is a command press mode; a sequence press has no self-long.
    if (row.action?.kind !== "command") return null;
    if (sameLongAction(existingLong, row.action, map)) return undefined;
    return commandAction(row.action, 2);
  }
  if (row.pressMode === "custom" && row.longPress) {
    if (sameLongAction(existingLong, row.longPress, map)) return undefined;
    if (row.longPress.kind === "activity") {
      return {
        __type: "ButtonActivityAction",
        "ActivityId-": Number(row.longPress.activityId),
        Order: 0,
        EventType: 2,
        Id: 0,
      };
    }
    if (row.longPress.kind === "sequence") {
      return {
        __type: "ButtonSequenceAction",
        SequenceId: Number(sequenceIdIn(row.longPress.sequenceId)),
        Order: 0,
        EventType: 2,
        Id: 0,
      };
    }
    if (row.longPress.kind === "command" || (row.longPress.deviceId && row.longPress.command)) {
      return commandAction(row.longPress, 2);
    }
  }
  return undefined; // custom long the editor can't show: leave it alone
}

/* Logitech's key order for an on-screen button. */
function newButton(row, activityId, buttonId, sequenceIdIn) {
  return {
    FunctionGroupType: 0,
    ButtonImageKey: null,
    "ImageId-": 0,
    MenuItem: { IndexInMenu: row.slot, MenuName: `Activity.${activityId}` },
    ButtonId: buttonId,
    ButtonState: 1,
    ButtonAction: row.action.kind === "sequence"
      ? {
          __type: "ButtonSequenceAction",
          SequenceId: Number(sequenceIdIn(row.action.sequenceId)),
          Order: 0,
          EventType: 0,
          Id: 0,
        }
      : commandAction(row.action, 0),
    TextOnRemote: row.label,
    __type: "SoftRemoteButton",
    ButtonImagePath: null,
    ButtonDoublePressAction: row.doublePress ?? null,
    ButtonLongPressAction: longActionFor(row, sequenceIdIn) ?? null,
  };
}

/* A new map copies the surface and remote ids from a sibling of the same remote. */
function newMap(config, activityId, alloc, remote = TOUCH_REMOTE) {
  const sibling = siblingMap(config, remote);
  if (!sibling) {
    throw new Error(isScreenRemote(remote)
      ? "This hub has no remote with a screen to add buttons to."
      : "This hub has no keys for this remote to model new ones on.");
  }
  return {
    "ButtonMapId-": alloc.mapId(),
    "ActivityId-": Number(activityId),
    Buttons: [],
    "ButtonMapSurfaceId-": sibling["ButtonMapSurfaceId-"] ?? null,
    __type: "ActivityButtonMap",
    "RemoteId-": sibling["RemoteId-"] ?? null,
    ButtonMapIdentifier: touchMapIdentifier(activityId, remote),
    DateModified: null,
    Sequences: [],
    "SurfaceId-": sibling["SurfaceId-"] ?? null,
  };
}

/**
 * The hub's MapList with the draft written into the activity's touch map.
 * Every other map, and every button the editor doesn't own, is copied as
 * is; changed buttons keep their key order and unknown fields. Throws when
 * the screen changed on the hub since the draft was read, or when the
 * result would not pass validation.
 * Hard keys and gestures pass through untouched here; use
 * buildTouchControlsMapList to write all three together.
 */
export function buildTouchMapList(config, draft, { now = Date.now() } = {}) {
  return buildTouchControlsMapList(config, { soft: draft }, { now });
}

/* A map's buttons with its hard keys set to `rows` (the remote's spelling):
   a key not in the rows is dropped, a changed key keeps its ButtonId and
   unknown fields, a new key is added. Other buttons are untouched. */
function writeHardKeys(map, rows, alloc, remote, sequenceIdIn) {
  const byKey = new Map(rows.map((r) => [String(r.buttonKey || r.key), r]));
  const buttons = [];
  const seen = new Set();
  for (const button of map.Buttons) {
    if (!isHardButton(button)) {
      buttons.push(button);
      continue;
    }
    const key = String(button.ButtonKey ?? "");
    const row = byKey.get(key);
    if (!row) {
      // Removed hard key: drop it (explicit remove leaves no gap; keys are fixed).
      continue;
    }
    seen.add(key);
    if (row.action?.kind === "command") {
      if (typeOf(button.ButtonAction).includes("ButtonCommandAction")) {
        button.ButtonAction["DeviceId-"] = Number(row.action.deviceId);
        button.ButtonAction.CommandName = row.action.command;
        button.ButtonAction["FunctionId-"] = Number(row.action.functionId) || 0;
        button.ButtonAction.EventType = 1;
      } else {
        button.ButtonAction = commandAction(row.action, 1);
      }
      if (row.pressMode != null) {
        const long = longActionFor(row, sequenceIdIn, button.ButtonLongPressAction, map);
        if (long !== undefined) button.ButtonLongPressAction = long;
        if (row.doublePress !== undefined) button.ButtonDoublePressAction = row.doublePress;
      }
    } else if (row.action?.kind === "sequence") {
      button.ButtonAction = {
        __type: "ButtonSequenceAction",
        SequenceId: Number(sequenceIdIn(row.action.sequenceId)),
        Order: 0,
        EventType: 1,
        Id: 0,
      };
      if (row.pressMode != null) {
        const long = longActionFor(row, sequenceIdIn, button.ButtonLongPressAction, map);
        if (long !== undefined) button.ButtonLongPressAction = long;
        if (row.doublePress !== undefined) button.ButtonDoublePressAction = row.doublePress;
      }
    }
    buttons.push(button);
  }
  for (const row of rows) {
    const key = String(row.buttonKey || row.key);
    if (seen.has(key) || !row.action || (row.action.kind !== "command" && row.action.kind !== "sequence")) continue;
    // New hard key: check if map already had it (should have been seen); else add.
    const exists = map.Buttons.some((b) => isHardButton(b) && String(b.ButtonKey) === key);
    if (exists) continue;
    buttons.push({
      ButtonId: alloc.id(),
      __type: "HardRemoteButton",
      ButtonAction: row.action.kind === "sequence"
        ? {
            __type: "ButtonSequenceAction",
            SequenceId: Number(sequenceIdIn(row.action.sequenceId)),
            Order: 0,
            EventType: 1,
            Id: 0,
          }
        : commandAction(row.action, 1),
      ButtonDoublePressAction: row.doublePress ?? null,
      // Logitech's maps for remotes without a screen keep number keys in the number-pad group.
      FunctionGroupType: !isScreenRemote(remote) && /^Number\d$/.test(key) ? NUMPAD_GROUP : 0,
      ButtonState: 1,
      ButtonKey: key,
      ButtonLongPressAction: longActionFor(row, sequenceIdIn) ?? null,
    });
  }
  return buttons;
}

/**
 * Write soft rows, hard keys and gestures together.
 * `edits` may contain { soft, hard, gestures } drafts; missing sections pass through.
 * - soft: draft from readTouchScreen (rows with pressMode/longPress).
 * - hard: { rows: [{ buttonKey, action, pressMode, longPress }] } or array; null buttonId adds.
 * - gestures: { rows: [{ gestureKey, action, longPress, doublePress }] }.
 * - twins: [{ remote, rows, base }]: other remotes' hard keys, when the
 *   editor changed them too (keys mirror unless set for one remote only).
 * `remote` picks the map: the Touch's (16417, default) or the Smart
 * Control's (16414, hard keys only). Never writes ButtonHomeControlAction.
 */
export function buildTouchControlsMapList(config, edits, { now = Date.now(), remote = TOUCH_REMOTE } = {}) {
  const softDraft = edits?.soft ?? edits;
  const hardEdits = edits?.hard ?? null;
  const gestureEdits = edits?.gestures ?? null;
  const twinEdits = (edits?.twins ?? []).filter((t) => t?.rows);
  const activityId = softDraft.activityId ?? hardEdits?.activityId ?? gestureEdits?.activityId;
  if (!activityId) throw new Error("No activity for this screen.");
  if (!(config?.activityList?.Activities ?? []).some((a) => String(a?.["Id-"]) === activityId)) {
    throw new Error("This activity isn't on the hub any more.");
  }
  const baseMap = touchMap(config, activityId, remote);
  const baseText = softDraft.base ?? hardEdits?.base ?? gestureEdits?.base ?? JSON.stringify(baseMap);
  if (JSON.stringify(baseMap) !== baseText) {
    throw new Error("This screen changed on the hub since you opened it. Reopen it to see the latest.");
  }
  const mapList = cloneJsonResource(config.mapList);
  const alloc = createAllocator(config);
  const identifier = touchMapIdentifier(activityId, remote);
  let map = mapList.ButtonMaps.find((m) => m?.ButtonMapIdentifier === identifier);
  if (!map) {
    map = newMap(config, activityId, alloc, remote);
    mapList.ButtonMaps.push(map);
  }
  // --- sequences: first, so the rows below can run a new or edited one ---
  const newSequenceIds = applySequenceDraft(mapList, activityId, edits?.sequences ?? null, map,
    () => freshSequenceId(mapList, alloc));
  const resolveSeq = sequenceIdResolver(config, mapList, map, alloc, activityId, newSequenceIds);
  // --- soft rows ---
  if (softDraft?.rows) {
    const rowsById = new Map(softDraft.rows.filter((r) => r.buttonId != null).map((r) => [String(r.buttonId), r]));
    const buttons = [];
    for (const button of map.Buttons) {
      if (!isScreenButton(button) || !owns(button)) {
        buttons.push(button);
        continue;
      }
      const row = rowsById.get(String(button.ButtonId));
      if (!row) continue; // removed
      button.TextOnRemote = row.label;
      button.MenuItem.IndexInMenu = row.slot;
      if (row.action.kind === "sequence") {
        button.ButtonAction = {
          __type: "ButtonSequenceAction",
          SequenceId: Number(resolveSeq(row.action.sequenceId)),
          Order: 0,
          EventType: 0,
          Id: 0,
        };
      } else if (row.action.kind === "command" && !sameCommand(button.ButtonAction, row.action)) {
        if (typeOf(button.ButtonAction).includes("ButtonCommandAction")) {
          button.ButtonAction["DeviceId-"] = Number(row.action.deviceId);
          button.ButtonAction.CommandName = row.action.command;
          button.ButtonAction["FunctionId-"] = Number(row.action.functionId) || 0;
          button.ButtonAction.EventType = 0;
        } else {
          button.ButtonAction = commandAction(row.action, 0);
        }
      } else if (row.action.kind === "command" && typeOf(button.ButtonAction).includes("ButtonCommandAction")) {
        button.ButtonAction.EventType = 0;
      }
      // Press mode: old drafts (pressMode == null) leave the hub value alone.
      const long = longActionFor(row, resolveSeq, button.ButtonLongPressAction, map);
      if (long !== undefined) button.ButtonLongPressAction = long;
      buttons.push(button);
    }
    for (const row of softDraft.rows) {
      if (row.buttonId == null) buttons.push(newButton(row, activityId, alloc.id(), resolveSeq));
    }
    map.Buttons = buttons;
  }
  // --- hard keys ---
  if (hardEdits?.rows) map.Buttons = writeHardKeys(map, hardEdits.rows, alloc, remote, resolveSeq);
  // --- gestures ---
  if (gestureEdits?.rows) {
    const byKey = new Map(gestureEdits.rows.map((r) => [String(r.gestureKey || r.key), r]));
    const buttons = [];
    const seen = new Set();
    for (const button of map.Buttons) {
      if (!isGestureButton(button)) {
        buttons.push(button);
        continue;
      }
      const key = String(button.ButtonKey ?? "");
      const row = byKey.get(key);
      if (!row) continue; // removed
      seen.add(key);
      // Only what the owner changed is written: a gesture they didn't touch
      // keeps its actions and EventType as they are (Logitech's and the
      // hardware-tested ones use EventType 1).
      if (row.action?.kind === "command" && !sameCommand(button.ButtonAction, row.action)) {
        if (typeOf(button.ButtonAction).includes("ButtonCommandAction")) {
          button.ButtonAction["DeviceId-"] = Number(row.action.deviceId);
          button.ButtonAction.CommandName = row.action.command;
          button.ButtonAction["FunctionId-"] = Number(row.action.functionId) || 0;
        } else {
          button.ButtonAction = commandAction(row.action, GESTURE_EVENT_TYPE);
        }
      }
      if (row.longPress && !sameCommand(button.ButtonLongPressAction, row.longPress)) {
        button.ButtonLongPressAction = commandAction(row.longPress, 2);
      } else if (row.longPress === null && describeCommandAction(button.ButtonLongPressAction)) {
        button.ButtonLongPressAction = null;
      }
      if (row.doublePress !== undefined) button.ButtonDoublePressAction = row.doublePress;
      buttons.push(button);
    }
    for (const row of gestureEdits.rows) {
      const key = String(row.gestureKey || row.key);
      if (seen.has(key)) continue;
      const exists = map.Buttons.some((b) => isGestureButton(b) && String(b.ButtonKey) === key);
      if (exists) continue;
      if (!row.action || row.action.kind !== "command") continue;
      buttons.push({
        ButtonId: alloc.id(),
        __type: "GestureRemoteButton",
        ButtonAction: commandAction(row.action, GESTURE_EVENT_TYPE),
        ButtonDoublePressAction: row.doublePress ?? null,
        FunctionGroupType: 0,
        ButtonState: 1,
        ButtonKey: key,
        ButtonLongPressAction: row.longPress ? commandAction(row.longPress, 2) : null,
      });
    }
    map.Buttons = buttons;
  }
  map.DateModified = harmonyDate(now);
  // --- the other remote's hard keys ---
  for (const edit of twinEdits) {
    if (JSON.stringify(touchMap(config, activityId, edit.remote)) !== edit.base) {
      throw new Error("These keys changed on the hub since you opened them. Reopen to see the latest.");
    }
    const twinId = touchMapIdentifier(activityId, edit.remote);
    let twin = mapList.ButtonMaps.find((m) => m?.ButtonMapIdentifier === twinId);
    if (!twin) {
      twin = newMap(config, activityId, alloc, edit.remote);
      mapList.ButtonMaps.push(twin);
    }
    twin.Buttons = writeHardKeys(twin, edit.rows, alloc, edit.remote,
      sequenceIdResolver(config, mapList, twin, alloc, activityId, newSequenceIds));
    twin.DateModified = harmonyDate(now);
  }
  const errors = validateMapList(mapList, config);
  if (errors.length) {
    throw new Error(!isScreenRemote(remote)
      ? `The new keys would not load on the hub: ${errors[0]}`
      : `The new screen would not load on the remote: ${errors[0]}`);
  }
  return mapList;
}

/** The three resources for /api/activity-save; only MapList changes. The
    other two go back exactly as the hub sent them, never made up. */
export function touchSavePayload(config, draft, options) {
  if (!Array.isArray(config?.activityList?.Activities) || !Array.isArray(config?.functionList?.FunctionMaps)) {
    throw new Error("The hub's setup didn't load completely. Reload and try again.");
  }
  const edits = draft?.soft || draft?.rows ? { soft: draft.rows ? draft : draft } : draft;
  return {
    baseRevision: config.revision,
    activityList: cloneJsonResource(config.activityList),
    mapList: buildTouchControlsMapList(config, edits, options),
    functionList: cloneJsonResource(config.functionList),
  };
}

/**
 * Save Touch/remote controls, rebasing ONCE onto a freshly reloaded config when
 * a 409 Conflict came from an unrelated resource change (e.g. an HA device push
 * or another activity), while refusing to overwrite if this activity's own map
 * or edited twin maps changed on the hub.
 */
export async function saveTouchWithRebase({
  getConfig,
  reloadConfig,
  buildPayload,
  activityId,
  base,
  remote = TOUCH_REMOTE,
  twins = [],
  saveFn,
}) {
  const initial = getConfig();
  let payload = buildPayload(initial);
  if (initial) {
    const precheck = controlsSaveOutcome(initial, activityId, base, payload.mapList, { remote, twins });
    if (precheck !== "unchanged") {
      const conflict = new Error("this screen changed on the hub while you were editing it");
      conflict.status = 409;
      conflict.lastPayload = payload;
      conflict.reloaded = true;
      throw conflict;
    }
  }
  try {
    const result = await saveFn(payload);
    return { result, payload, rebased: false };
  } catch (error) {
    if (error?.status !== 409) {
      error.lastPayload = payload;
      throw error;
    }
    await reloadConfig();
    const fresh = getConfig();
    const outcome = fresh
      ? controlsSaveOutcome(fresh, activityId, base, payload.mapList, { remote, twins })
      : "unknown";
    if (outcome !== "unchanged") {
      error.lastPayload = payload;
      error.reloaded = true;
      throw error;
    }
    payload = buildPayload(fresh);
    try {
      const result = await saveFn(payload);
      return { result, payload, rebased: true };
    } catch (retryError) {
      retryError.lastPayload = payload;
      throw retryError;
    }
  }
}
