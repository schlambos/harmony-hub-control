/* The advanced editor's rules (docs/ADVANCED_EDITOR_REBUILD.md §8.3, with
   the adversarial review's B3/B4): what the hub refuses, what would break a
   paired remote, and the fix for each. Pure: no DOM, no network.

   checkGraph(graph, { activityId, oldMapList }) runs every rule on a whole
   graph ({ activityList, mapList, functionList, deviceList }) and returns
   issues: { rule, severity, blocks, hub, message, activityId, other, fix }.
   - `hub` rules mirror validateGraph() in payload/activity/codexactivity.lua
     line by line (LUA_CONTRACT maps every `return nil` to a rule, and the
     contract test runs each against the Lua). They look at the whole graph,
     because the hub refuses the whole save for any of them.
   - The other rules are the editor's own: the hub accepts the data, but the
     paired remote would not work. They look at the selected activity only.
   Every error blocks Save. A fix is { id, label, changes, other }: `changes`
   lists exactly what applyFixes() will do, `other` says it touches other
   activities (the view asks first). Nothing here runs on load. */

import { cloneJsonResource as clone, composeKeyboardHidMap, createAllocator, isKeyboardHidActivityMap } from "../wizard-model.js";
import { inputNames } from "./device-settings-model.js";

export const ACTION_FIELDS = ["ButtonAction", "ButtonLongPressAction", "ButtonDoublePressAction"];
const SURFACE_KEYS = ["ButtonMapSurfaceId-", "RemoteId-", "SurfaceId-"];

export const text = (v) => (v == null ? "" : String(v));
export const typeOf = (v) => (v && typeof v === "object" ? text(v.__type) : "");
const isObj = (v) => v !== null && typeof v === "object";
const isList = (v) => isObj(v); // a Lua table: a JSON array or object
const each = (v) => (Array.isArray(v) ? v : []);
export const isActivityMap = (m) => typeOf(m).includes("ActivityButtonMap");
export const isActivityFunctionMap = (m) => typeOf(m).includes("ActivityFunctionMap");
const harmonyDate = () => `/Date(${Date.now()}+0000)/`;
const positive = (v) => Number.isSafeInteger(Number(v)) && Number(v) > 0;

/** codexactivity.lua normalizedId: integer numbers and integer strings. */
export function normalizedId(value) {
  if (typeof value === "number") return Number.isInteger(value) ? String(value) : null;
  if (typeof value === "string" && /^-?\d+$/.test(value)) return value;
  return null;
}

export function activityName(activity) {
  return text(activity?.Name || activity?.ActivityDisplayName) || `Activity ${text(activity?.["Id-"])}`;
}

export function deviceEntries(graph) {
  const list = graph?.deviceList?.DevicesWithFeatures ?? graph?.deviceList?.Devices;
  return Array.isArray(list) ? list : null;
}

function deviceIdSet(graph) {
  const entries = deviceEntries(graph);
  if (!entries) return null;
  const ids = new Set();
  for (const entry of entries) {
    const device = isObj(entry) ? (entry.Device ?? entry) : null;
    const id = device && normalizedId(device["Id-"] ?? device.Id);
    if (id) ids.add(id);
  }
  return ids;
}

const missingDevice = (ids, raw) => raw != null && !(normalizedId(raw) && ids.has(normalizedId(raw)));

function deviceEntry(graph, id) {
  return (deviceEntries(graph) ?? []).find((e) => text((e?.Device ?? e)?.["Id-"]) === text(id)) ?? null;
}

export function deviceLabel(graph, id) {
  const d = deviceEntry(graph, id)?.Device;
  return text(d?.Name || d?.FriendlyName) || `device ${text(id)}`;
}

export function mapsOf(graph, activityId) {
  return each(graph?.mapList?.ButtonMaps).filter((m) => isObj(m) && text(m["ActivityId-"]) === text(activityId));
}

export function remotePrefix(map) {
  return text(map?.ButtonMapIdentifier).match(/^(.+?)Activity-?\d+$/)?.[1] ?? "";
}

/** One activity map per remote surface: by ButtonMapIdentifier prefix (#86). */
export function surfaceKey(map) {
  if (isKeyboardHidActivityMap(map)) return "16420";
  const prefix = remotePrefix(map);
  if (prefix) return prefix;
  const ids = SURFACE_KEYS.map((k) => map?.[k]);
  return ids.every((v) => v == null) ? "" : ids.map(text).join("|");
}

function surfaceTemplate(graph, prefix) {
  return each(graph?.mapList?.ButtonMaps).find((m) => isObj(m) &&
    text(m.ButtonMapIdentifier).startsWith(prefix) && SURFACE_KEYS.every((k) => m[k] != null)) ?? null;
}

export function isBluetoothKeyboard(graph, deviceId) {
  const d = deviceEntry(graph, deviceId)?.Device;
  return Boolean(d) && Number(d.Transport) === 32 && d.IsKeyboardAssociated !== false;
}

const hasAction = (button) => ACTION_FIELDS.some((f) => isObj(button?.[f]));

/* -- Hub rules: validateGraph() in codexactivity.lua -------------------------- */

/* Each `return nil` in validateGraph, in source order (by the line's own
   words), and the rule that catches the same data first. tools/webui-sim/test/advanced-editor-
   contract.test.mjs reads the Lua and fails when a line is missing here or a
   rule's negative case passes the Lua. */
export const LUA_CONTRACT = [
  ["ActivityList.Activities must be an array", "shape"],
  ["MapList.ButtonMaps must be an array", "shape"],
  ["FunctionList.FunctionMaps must be an array", "shape"],
  ["DeviceList.DevicesWithFeatures must be an array", "shape"],
  ["ActivityList contains a non-object activity", "activity-shape"],
  ["ActivityList contains an invalid activity ID", "activity-id"],
  ["ActivityList contains duplicate activity ID", "activity-id"],
  ["has an invalid Roles value", "activity-shape"],
  ["roleError", "missing-device"],
  ["MapList contains a non-object button map", "map-shape"],
  ["mapError", "orphan-map"],
  ["mapDeviceError", "missing-device"],
  ["\" has an unknown or missing __type", "map-shape"],
  ["is missing its Buttons array", "map-shape"],
  ["has an invalid Sequences value", "sequence-shape"],
  ["has a sequence without a SequenceId", "sequence-shape"],
  ["is missing its Actions array", "sequence-shape"],
  ["has a step with an unknown or missing __type", "sequence-shape"],
  ["stepDeviceError", "missing-device"],
  ["has a delay step without a numeric Duration", "sequence-shape"],
  ["has a step with an unknown or missing __type", "sequence-shape"],
  ["contains a non-object button", "button-shape"],
  ["has a button with an unknown or missing __type", "button-shape"],
  ["button is missing ButtonKey", "button-shape"],
  ["soft button has an invalid MenuItem.IndexInMenu", "button-shape"],
  ["has duplicate IndexInMenu", "menu-slot"],
  ["actionDeviceError", "missing-device"],
  ["actionActivityError", "stale-shortcut"],
  ["button references missing sequence", "missing-sequence"],
  ["FunctionList contains a non-object function map", "function-shape"],
  ["FunctionList references missing activity", "orphan-map"],
  ["FunctionList contains duplicate activity map", "function-duplicate"],
  ["functionDeviceError", "missing-device"],
  ["FunctionList contains unknown function map type", "function-shape"],
  ["FunctionList contains a map without FunctionGroups", "function-shape"],
  ["FunctionList contains an invalid function group", "function-shape"],
  ["functionError", "missing-device"],
  ["FunctionList is missing activity map", "function-missing"],
];

/* commitActivityResources() answers that no editor rule can foresee; the
   save result handles each (advanced-editor-model.js classifyError). */
export const COMMIT_ONLY = [
  ["configReady.blockerOff", "error"],
  ["activity resources changed since this editor loaded", "conflict"],
  ["activityReadError", "error"],
  ["mapReadError", "error"],
  ["functionReadError", "error"],
  ["deviceReadError", "error"],
  ["validationError", "rules"],
  ["a Harmony sync is in progress", "error"],
];

function hubIssues(graph, oldMapList, push) {
  const acts = graph?.activityList?.Activities;
  const maps = graph?.mapList?.ButtonMaps;
  const fns = graph?.functionList?.FunctionMaps;
  const devices = deviceIdSet(graph);
  if (!isList(acts) || !isList(maps) || !isList(fns) || !devices) {
    push("shape", "The hub's activity lists are not loaded. Reload from the hub.", null);
    return;
  }
  const activityIds = new Set();
  for (const activity of each(acts)) {
    if (!isObj(activity) || Array.isArray(activity)) {
      push("activity-shape", "An activity in the list is not an object.", null);
      continue;
    }
    const id = normalizedId(activity["Id-"]);
    if (!id || id === "-1") push("activity-id", `“${activityName(activity)}” has an invalid activity ID.`, null);
    else if (activityIds.has(id)) push("activity-id", `Activity ID ${id} is used twice.`, id);
    else activityIds.add(id);
    if (!isList(activity.Roles)) push("activity-shape", `“${activityName(activity)}” has an invalid Roles value.`, id);
    for (const role of each(activity.Roles)) {
      if (missingDevice(devices, isObj(role) ? role["DeviceId-"] : null)) {
        push("missing-device", `“${activityName(activity)}” uses ${text(role["DeviceId-"])}, a device the hub no longer has.`, id);
      }
    }
  }
  const baseline = baselineSlots(oldMapList);
  for (const map of each(maps)) {
    if (!isObj(map) || Array.isArray(map)) {
      push("map-shape", "A button map in the list is not an object.", null);
      continue;
    }
    const label = text(map.ButtonMapIdentifier || map["ButtonMapId-"] || "unknown");
    const owner = map["ActivityId-"];
    const ownerId = owner == null ? null : normalizedId(owner);
    const at = ownerId && ownerId !== "-1" ? ownerId : null;
    if (owner != null && (!ownerId || (ownerId !== "-1" && !activityIds.has(ownerId)))) {
      push("orphan-map", `Button map ${label} belongs to activity ${text(owner)}, which no longer exists.`, ownerId);
    }
    if (missingDevice(devices, map["DeviceId-"])) {
      push("missing-device", `Button map ${label} is for ${text(map["DeviceId-"])}, a device the hub no longer has.`, at);
    }
    const type = typeOf(map);
    const activityMap = type.includes("ActivityButtonMap");
    if (!activityMap && !type.includes("DeviceButtonMap") && !type.includes("RootButtonMap")) {
      push("map-shape", `Button map ${label} has an unknown or missing __type.`, at);
    }
    if (!isList(map.Buttons)) push("map-shape", `Button map ${label} has no Buttons list.`, at);
    const sequenceIds = new Set();
    if (map.Sequences != null) {
      if (!isList(map.Sequences)) push("sequence-shape", `Button map ${label} has an invalid Sequences value.`, at);
      for (const sequence of each(map.Sequences)) {
        if (!isObj(sequence) || sequence.SequenceId == null) {
          push("sequence-shape", `Button map ${label} has a sequence without a SequenceId.`, at);
          continue;
        }
        const sid = text(sequence.SequenceId);
        if (!isList(sequence.Actions)) push("sequence-shape", `Sequence ${sid} in ${label} has no Actions list.`, at);
        sequenceIds.add(sid);
        for (const step of each(sequence.Actions)) {
          const stepType = isObj(step) && typeof step.__type === "string" ? step.__type : null;
          if (stepType?.includes("ButtonCommandAction")) {
            if (missingDevice(devices, step["DeviceId-"])) {
              push("missing-device", `Sequence ${sid} in ${label} sends to ${text(step["DeviceId-"])}, a device the hub no longer has.`, at);
            }
          } else if (stepType?.includes("ButtonDelayAction")) {
            if (typeof step.Duration !== "number") push("sequence-shape", `Sequence ${sid} in ${label} has a wait without a number of milliseconds.`, at);
          } else {
            push("sequence-shape", `Sequence ${sid} in ${label} has a step of an unknown kind.`, at);
          }
        }
      }
    }
    const slots = new Map();
    const base = baseline.get(text(map.ButtonMapIdentifier)) ?? new Map();
    for (const button of each(map.Buttons)) {
      if (!isObj(button) || Array.isArray(button)) {
        push("button-shape", `Button map ${label} has a button that is not an object.`, at);
        continue;
      }
      const bt = typeOf(button);
      const soft = bt.includes("SoftRemoteButton");
      const hard = bt.includes("HardRemoteButton");
      const gesture = bt.includes("GestureRemoteButton");
      if (!soft && !hard && !gesture) push("button-shape", `Button map ${label} has a button of an unknown kind.`, at);
      if ((hard || gesture) && (typeof button.ButtonKey !== "string" || !button.ButtonKey)) {
        push("button-shape", `Button map ${label} has a button without a key name.`, at);
      }
      if (soft) {
        const index = isObj(button.MenuItem) ? button.MenuItem.IndexInMenu : null;
        if (typeof index !== "number" || !Number.isInteger(index) || index < 0) {
          push("button-shape", `Button map ${label} has an on-screen button without a slot.`, at);
        } else if (activityMap) {
          const key = `${button.FunctionGroupType === 2 ? "pad" : "soft"}:${index}`;
          const count = (slots.get(key) ?? 0) + 1;
          slots.set(key, count);
          const allowed = base.get(key) ?? 0;
          if (count > 1 && (allowed <= 1 || count > allowed)) {
            push("menu-slot", `Two on-screen buttons in ${label} use slot ${index}. Move one in On-screen buttons.`, at);
          }
        }
      }
      for (const field of ACTION_FIELDS) {
        const action = button[field];
        if (!isObj(action)) continue;
        if (missingDevice(devices, action["DeviceId-"])) {
          push("missing-device", `${text(button.ButtonKey) || "A button"} in ${label} sends to ${text(action["DeviceId-"])}, a device the hub no longer has.`, at);
        }
        const target = action["ActivityId-"];
        if (target != null) {
          const tid = normalizedId(target);
          if (!tid || (tid !== "-1" && !activityIds.has(tid))) {
            push("stale-shortcut", `${text(button.ButtonKey) || "A button"} in ${label} starts activity ${text(target)}, which no longer exists.`, at);
          }
        }
        if (typeOf(action).includes("ButtonSequenceAction") && !sequenceIds.has(text(action.SequenceId === undefined ? "nil" : action.SequenceId))) {
          push("missing-sequence", `${text(button.ButtonKey) || text(button.TextOnRemote) || "A button"} in ${label} runs sequence ${text(action.SequenceId)}, which that map doesn't have.`, at);
        }
      }
    }
  }
  const fnFor = new Set();
  for (const fn of each(fns)) {
    if (!isObj(fn) || Array.isArray(fn)) {
      push("function-shape", "A control-group map is not an object.", null);
      continue;
    }
    const type = typeOf(fn);
    let at = null;
    if (type.includes("ActivityFunctionMap")) {
      const id = normalizedId(fn["ActivityId-"]);
      at = id;
      if (!id || !activityIds.has(id)) push("orphan-map", `Control groups for activity ${text(fn["ActivityId-"])}, which no longer exists.`, id);
      else if (fnFor.has(id)) push("function-duplicate", `Activity ${id} has two control-group maps.`, id);
      else fnFor.add(id);
    } else if (type.includes("DeviceFunctionMap")) {
      if (missingDevice(devices, fn["DeviceId-"])) push("missing-device", `Control groups for ${text(fn["DeviceId-"])}, a device the hub no longer has.`, null);
    } else {
      push("function-shape", `A control-group map has an unknown type “${type}”.`, null);
    }
    if (!isList(fn.FunctionGroups)) push("function-shape", "A control-group map has no FunctionGroups list.", at);
    for (const group of each(fn.FunctionGroups)) {
      if (!isObj(group) || !isList(group.Functions)) {
        push("function-shape", "A control group is not valid.", at);
        continue;
      }
      for (const action of each(group.Functions)) {
        if (missingDevice(devices, isObj(action) ? action["DeviceId-"] : null)) {
          push("missing-device", `Control group “${text(group.Name)}” uses ${text(action?.["DeviceId-"])}, a device the hub no longer has.`, at);
        }
      }
    }
  }
  for (const id of activityIds) {
    if (!fnFor.has(id)) push("function-missing", `Activity ${id} has no control-group map.`, id);
  }
}

/* The hub lets a duplicate slot through when the saved map already had it
   (Logitech exports, #178): validateGraph's 5th argument. */
function baselineSlots(oldMapList) {
  const out = new Map();
  for (const map of each(oldMapList?.ButtonMaps)) {
    const id = text(map?.ButtonMapIdentifier);
    if (!id || out.has(id) || !isActivityMap(map) || !isList(map.Buttons)) continue;
    const counts = new Map();
    out.set(id, counts);
    for (const b of each(map.Buttons)) {
      const index = typeOf(b).includes("SoftRemoteButton") && isObj(b.MenuItem) ? b.MenuItem.IndexInMenu : null;
      if (typeof index === "number" && Number.isInteger(index) && index >= 0) {
        const key = `${b.FunctionGroupType === 2 ? "pad" : "soft"}:${index}`;
        counts.set(key, (counts.get(key) ?? 0) + 1);
      }
    }
  }
  return out;
}

/* -- The editor's own rules, for the selected activity ----------------------- */

function editorIssues(graph, activityId, push) {
  const acts = each(graph?.activityList?.Activities);
  const activity = acts.find((a) => text(a?.["Id-"]) === text(activityId));
  if (!activity) return;
  const id = text(activityId);
  const name = text(activity.Name).trim();
  const clash = acts.filter((a) => a !== activity && text(a?.Name).trim().toLowerCase() === name.toLowerCase());
  if (!name) push("name", "The activity needs a name: Home Assistant and MQTT find activities by name.", id);
  else if (clash.length) push("name", `Another activity is already called “${text(clash[0].Name)}”. Home Assistant and MQTT find activities by name, so give this one a different name.`, id);

  const maps = mapsOf(graph, id);
  for (const map of maps.filter(isActivityMap)) {
    const label = text(map.ButtonMapIdentifier) || "a button map";
    if (!positive(map["ButtonMapId-"]) || each(map.Buttons).some((b) => isObj(b) && !positive(b.ButtonId))) {
      push("remote-ids", `${label} has a map or button without an ID, so the remote can't send it.`, id);
    }
    if (each(map.Buttons).some((b) => isObj(b) && Number(b.ButtonState) !== 1)) {
      push("button-state", `${label} has buttons turned off (ButtonState not 1), so the remote won't send them.`, id);
    }
    const suffix = text(map.ButtonMapIdentifier).match(/Activity(-?\d+)$/)?.[1];
    if (suffix !== id) push("map-identity", `${label} doesn't name this activity (it should end in Activity${id}), so the remote loads the wrong map.`, id);
    const prefix = remotePrefix(map);
    if (SURFACE_KEYS.some((k) => map[k] == null) && prefix && surfaceTemplate(graph, prefix)) {
      push("map-identity", `${label} is missing its remote or surface ID, so the remote shows no screen for it.`, id);
    }
    if (each(map.Buttons).some((b) => isObj(b) && !hasAction(b))) {
      push("empty-button", `${label} has buttons that do nothing; the paired remote stops responding on such a map.`, id);
    }
  }
  const names = new Map();
  for (const map of each(graph?.mapList?.ButtonMaps)) {
    const name = text(map?.ButtonMapIdentifier);
    if (name) names.set(name, (names.get(name) ?? 0) + 1);
  }
  for (const map of maps) {
    if ((names.get(text(map.ButtonMapIdentifier)) ?? 0) > 1) {
      push("map-duplicate", `Two maps are called ${text(map.ButtonMapIdentifier)}; the remote loads only one of them.`, id);
      break;
    }
  }
  const own = new Set(maps.filter(isActivityMap).map(surfaceKey));
  const others = new Map();
  for (const map of each(graph?.mapList?.ButtonMaps)) {
    const owner = text(map?.["ActivityId-"]);
    if (!isActivityMap(map) || owner === id || owner === "-1" || isKeyboardHidActivityMap(map)) continue;
    if (!acts.some((a) => text(a?.["Id-"]) === owner)) continue;
    const key = surfaceKey(map);
    if (key && !own.has(key) && !others.has(key)) others.set(key, map);
  }
  for (const [key] of others) push("surface-missing", `This activity has no map for remote ${key}, so that remote shows nothing while it runs.`, id);

  const roles = each(activity.Roles).filter(isObj);
  const keyboardRoles = new Set(roles.filter((r) => typeOf(r).includes("KeyboardTextEntryActivityRole")).map((r) => text(r["DeviceId-"])));
  for (const role of roles) {
    const dev = text(role["DeviceId-"]);
    if (!keyboardRoles.has(dev) && isBluetoothKeyboard(graph, dev)) {
      push("keyboard", `${deviceLabel(graph, dev)} is a Bluetooth keyboard device without a keyboard job, so the remote can't type into it.`, id);
      keyboardRoles.add(`checked:${dev}`);
    }
  }
  const hid = maps.filter(isKeyboardHidActivityMap);
  const needsHid = roles.some((r) => typeOf(r).includes("KeyboardTextEntryActivityRole"));
  if (needsHid && hid.length !== 1) push("keyboard", hid.length ? "This activity has more than one keyboard map." : "This activity has a keyboard job but no keyboard map, so the remote can't type.", id);
  if (!needsHid && hid.length) push("keyboard", "This activity has a keyboard map but no keyboard job.", id);

  const fn = each(graph?.functionList?.FunctionMaps).find((m) => isActivityFunctionMap(m) && text(m["ActivityId-"]) === id);
  const mode = text(fn?.UIModeName).match(/(\d+)$/)?.[1];
  if (fn && mode && mode !== id) push("function-name", `The control-group map names activity ${mode} instead of this one.`, id);

  for (const role of roles) {
    const input = text(role.SelectedInput?.Name);
    const entry = deviceEntry(graph, role["DeviceId-"]);
    if (input && entry && !inputNames(entry).includes(input)) {
      push("input", `${deviceLabel(graph, role["DeviceId-"])} doesn't list the input “${input}” any more. The activity keeps it as saved.`, id);
    }
  }
}

/* -- Rules table ------------------------------------------------------------------ */

const OTHER = true;
export const RULES = {
  shape: { hub: true, tab: "json" },
  "activity-shape": { hub: true, tab: "json" },
  "activity-id": { hub: true, tab: "json" },
  "map-shape": { hub: true, tab: "json" },
  "sequence-shape": { hub: true, tab: "json" },
  "button-shape": { hub: true, tab: "json" },
  "function-shape": { hub: true, tab: "groups" },
  "menu-slot": { hub: true, tab: "buttons" },
  "missing-device": { hub: true, tab: "setup", fix: "missing-devices" },
  "orphan-map": { hub: true, tab: "buttons", fix: "orphans" },
  "stale-shortcut": { hub: true, tab: "buttons", fix: "stale-shortcuts" },
  "missing-sequence": { hub: true, tab: "buttons", fix: "sequences" },
  "function-duplicate": { hub: true, tab: "groups", fix: "orphans" },
  "function-missing": { hub: true, tab: "groups", fix: "function-maps" },
  name: { tab: "setup", fix: "name" },
  "remote-ids": { tab: "buttons", fix: "remote-ids" },
  "button-state": { tab: "buttons", fix: "button-state" },
  "map-identity": { tab: "buttons", fix: "map-identity" },
  "empty-button": { tab: "buttons", fix: "empty-buttons" },
  "map-duplicate": { tab: "json" },
  "surface-missing": { tab: "buttons", fix: "surfaces" },
  keyboard: { tab: "setup", fix: "keyboard" },
  "function-name": { tab: "groups", warn: true },
  input: { tab: "setup", warn: true },
};

/** Every problem in `graph`; the selected activity's editor rules included. */
export function checkGraph(graph, { activityId = "", oldMapList = null } = {}) {
  const issues = [];
  const push = (rule, message, at) => {
    const def = RULES[rule];
    issues.push({
      rule,
      message,
      hub: Boolean(def.hub),
      severity: def.warn ? "warn" : "error",
      blocks: !def.warn,
      tab: def.tab,
      activityId: at == null ? "" : text(at),
      other: at != null && text(at) !== text(activityId),
      fix: def.fix ?? null,
    });
  };
  hubIssues(graph, oldMapList, push);
  if (activityId) editorIssues(graph, activityId, push);
  return issues;
}

/* -- Fixes ------------------------------------------------------------------------ */

function uniqueName(graph, wanted, selfId) {
  const taken = new Set(each(graph.activityList.Activities)
    .filter((a) => text(a?.["Id-"]) !== text(selfId)).map((a) => text(a?.Name).trim().toLowerCase()));
  const base = text(wanted).trim().replace(/ \(\d+\)$/, "") || "New activity";
  if (!taken.has(base.toLowerCase())) return base;
  for (let n = 2; ; n += 1) {
    const name = `${base} (${n})`;
    if (!taken.has(name.toLowerCase())) return name;
  }
}

export { uniqueName };

function forDevices(graph, visit) {
  const ids = deviceIdSet(graph) ?? new Set();
  const gone = (raw) => missingDevice(ids, raw);
  return visit(gone);
}

/** Each place that names a device the hub no longer has (#565). */
export function missingDeviceReferences(graph) {
  return forDevices(graph, (gone) => {
    const out = [];
    const names = new Map(each(graph.activityList?.Activities).map((a) => [text(a?.["Id-"]), activityName(a)]));
    for (const a of each(graph.activityList?.Activities)) {
      for (const r of each(a?.Roles)) if (gone(r?.["DeviceId-"])) out.push(`${activityName(a)}: the ${text(r.__type).replace(/ActivityRole$/, "") || "device"} job for device ${text(r["DeviceId-"])}`);
    }
    for (const m of each(graph.mapList?.ButtonMaps)) {
      const where = names.get(text(m?.["ActivityId-"])) ?? text(m?.ButtonMapIdentifier);
      if (gone(m?.["DeviceId-"])) {
        out.push(`${where}: button map ${text(m.ButtonMapIdentifier)} for device ${text(m["DeviceId-"])}`);
        continue;
      }
      for (const b of each(m?.Buttons)) for (const f of ACTION_FIELDS) {
        if (gone(b?.[f]?.["DeviceId-"])) out.push(`${where}: ${text(b.ButtonKey || b.TextOnRemote) || "a button"} (${text(b[f].CommandName) || "command"}) on device ${text(b[f]["DeviceId-"])}`);
      }
      for (const s of each(m?.Sequences)) for (const step of each(s?.Actions)) {
        if (gone(step?.["DeviceId-"])) out.push(`${where}: a step of sequence “${text(s.Name) || text(s.SequenceId)}” on device ${text(step["DeviceId-"])}`);
      }
    }
    for (const fn of each(graph.functionList?.FunctionMaps)) {
      if (typeOf(fn).includes("DeviceFunctionMap") && gone(fn?.["DeviceId-"])) {
        out.push(`Control groups of device ${text(fn["DeviceId-"])}`);
        continue;
      }
      for (const g of each(fn?.FunctionGroups)) for (const act of each(g?.Functions)) {
        if (gone(act?.["DeviceId-"])) out.push(`${names.get(text(fn["ActivityId-"])) ?? "Control groups"}: “${text(g.Name)}” on device ${text(act["DeviceId-"])}`);
      }
    }
    return out;
  });
}

function removeMissingDevices(graph) {
  forDevices(graph, (gone) => {
    for (const a of each(graph.activityList.Activities)) {
      if (Array.isArray(a?.Roles)) a.Roles = a.Roles.filter((r) => !gone(r?.["DeviceId-"]));
    }
    graph.mapList.ButtonMaps = each(graph.mapList.ButtonMaps).filter((m) => !gone(m?.["DeviceId-"]));
    for (const m of graph.mapList.ButtonMaps) {
      for (const b of each(m?.Buttons)) for (const f of ACTION_FIELDS) if (gone(b?.[f]?.["DeviceId-"])) b[f] = null;
      for (const s of each(m?.Sequences)) if (Array.isArray(s?.Actions)) s.Actions = s.Actions.filter((step) => !gone(step?.["DeviceId-"]));
    }
    graph.functionList.FunctionMaps = each(graph.functionList.FunctionMaps)
      .filter((fn) => !(typeOf(fn).includes("DeviceFunctionMap") && gone(fn?.["DeviceId-"])));
    for (const fn of graph.functionList.FunctionMaps) for (const g of each(fn?.FunctionGroups)) {
      if (Array.isArray(g?.Functions)) g.Functions = g.Functions.filter((act) => !gone(act?.["DeviceId-"]));
    }
  });
}

const activityIdSet = (graph) => new Set(each(graph.activityList.Activities).map((a) => normalizedId(a?.["Id-"])).filter(Boolean));

function orphanList(graph) {
  const ids = activityIdSet(graph);
  const out = [];
  const seen = new Set();
  for (const m of each(graph.mapList.ButtonMaps)) {
    const owner = m?.["ActivityId-"];
    if (owner != null && normalizedId(owner) !== "-1" && !ids.has(normalizedId(owner))) out.push(`Button map ${text(m.ButtonMapIdentifier || m["ButtonMapId-"])} of deleted activity ${text(owner)}`);
  }
  for (const fn of each(graph.functionList.FunctionMaps)) {
    if (!isActivityFunctionMap(fn)) continue;
    const id = normalizedId(fn["ActivityId-"]);
    if (!ids.has(id)) out.push(`Control groups of deleted activity ${text(fn["ActivityId-"])}`);
    else if (seen.has(id)) out.push(`A second control-group map of activity ${id}`);
    seen.add(id);
  }
  return out;
}

function removeOrphans(graph) {
  const ids = activityIdSet(graph);
  graph.mapList.ButtonMaps = each(graph.mapList.ButtonMaps).filter((m) => {
    const owner = m?.["ActivityId-"];
    return owner == null || normalizedId(owner) === "-1" || ids.has(normalizedId(owner));
  });
  const seen = new Set();
  graph.functionList.FunctionMaps = each(graph.functionList.FunctionMaps).filter((fn) => {
    if (!isActivityFunctionMap(fn)) return true;
    const id = normalizedId(fn["ActivityId-"]);
    if (!ids.has(id) || seen.has(id)) return false;
    seen.add(id);
    return true;
  });
}

function shortcutList(graph, clear = false) {
  const ids = activityIdSet(graph);
  const out = [];
  for (const m of each(graph.mapList.ButtonMaps)) for (const b of each(m?.Buttons)) for (const f of ACTION_FIELDS) {
    const target = b?.[f]?.["ActivityId-"];
    if (target == null || normalizedId(target) === "-1" || ids.has(normalizedId(target))) continue;
    out.push(`${text(b.ButtonKey || b.TextOnRemote) || "A button"} on ${text(m.ButtonMapIdentifier)} stops starting deleted activity ${text(target)}`);
    if (clear) b[f] = null;
  }
  return out;
}

/* A sequence press resolves in its own map only (#201): bring the sequence
   from another map of the same activity, or clear the press. */
export function carrySequence(source, target, sequenceId) {
  if (each(target.Sequences).some((s) => text(s?.SequenceId) === text(sequenceId))) return true;
  const found = each(source?.Sequences).find((s) => text(s?.SequenceId) === text(sequenceId));
  if (!found) return false;
  if (!Array.isArray(target.Sequences)) target.Sequences = [];
  target.Sequences.push(clone(found));
  return true;
}

function sequenceList(graph, apply = false) {
  const out = [];
  for (const m of each(graph.mapList.ButtonMaps)) {
    if (!isObj(m)) continue;
    const siblings = each(graph.mapList.ButtonMaps).filter((o) => o !== m && isObj(o) && m["ActivityId-"] != null &&
      text(o["ActivityId-"]) === text(m["ActivityId-"]));
    for (const b of each(m.Buttons)) for (const f of ACTION_FIELDS) {
      const action = b?.[f];
      if (!typeOf(action).includes("ButtonSequenceAction")) continue;
      if (each(m.Sequences).some((s) => text(s?.SequenceId) === text(action.SequenceId))) continue;
      const from = siblings.find((o) => each(o.Sequences).some((s) => text(s?.SequenceId) === text(action.SequenceId)));
      const key = text(b.ButtonKey || b.TextOnRemote) || "a button";
      out.push(from
        ? `${key} on ${text(m.ButtonMapIdentifier)}: copy sequence ${text(action.SequenceId)} from ${text(from.ButtonMapIdentifier)}`
        : `${key} on ${text(m.ButtonMapIdentifier)}: clear the press of missing sequence ${text(action.SequenceId)}`);
      if (apply && !(from && carrySequence(from, m, action.SequenceId))) b[f] = null;
    }
  }
  return out;
}

const FALLBACK_GROUPS = new Set(["NumericBasic", "Volume", "Channel", "NavigationBasic", "TransportBasic",
  "TransportRecording", "TransportExtended", "NavigationDVD", "NavigationDSTB", "PictureAdjustment", "GameType1",
  "GameType3", "NavigationExtended", "DisplayMode", "Setup", "ColoredButtons", "PlayMode", "MediaCenter", "RadioTuner"]);

const roleDevice = (activity, type) => text(each(activity?.Roles).find((r) => typeOf(r).includes(type))?.["DeviceId-"]);

/** The control groups the old editor composed from the roles: playback from
    the player, numbers and channels from the channel device, volume and
    picture from their devices. */
export function composeFunctionMap(graph, activity) {
  const id = text(activity["Id-"]);
  const supported = new Set();
  for (const fn of each(graph.functionList?.FunctionMaps)) {
    if (isActivityFunctionMap(fn)) for (const g of each(fn.FunctionGroups)) if (g?.Name) supported.add(text(g.Name));
  }
  const allowed = supported.size ? supported : FALLBACK_GROUPS;
  const groups = new Map();
  const add = (deviceId, accept, overwrite) => {
    const map = each(graph.functionList?.FunctionMaps).find((m) => typeOf(m).includes("DeviceFunctionMap") && text(m["DeviceId-"]) === deviceId);
    for (const g of each(map?.FunctionGroups)) {
      const name = text(g?.Name);
      if (name && allowed.has(name) && accept(name) && (overwrite || !groups.has(name))) groups.set(name, clone(g));
    }
  };
  const channel = roleDevice(activity, "ChannelChangingActivityRole");
  const play = ["PlayGame", "PlayMovie", "PlayMedia", "ChannelChanging", "KeyboardTextEntry", "Display"]
    .map((r) => roleDevice(activity, `${r}ActivityRole`)).find(Boolean);
  if (play) add(play, (n) => !["Power", "Miscellaneous", "Volume", "DisplayMode", "PictureAdjustment"].includes(n) && (n !== "Channel" || Boolean(channel)));
  if (channel) add(channel, (n) => n === "NumericBasic" || n === "Channel", true);
  const volume = roleDevice(activity, "VolumeActivityRole");
  if (volume) add(volume, (n) => n === "Volume", true);
  const display = roleDevice(activity, "DisplayActivityRole");
  if (display) add(display, (n) => n === "DisplayMode" || n === "PictureAdjustment", true);
  return {
    UIModeName: `Functions.UserConfigurator.${id}`,
    __type: "ActivityFunctionMap",
    "ActivityId-": Number(id),
    FunctionGroups: [...groups.values()],
  };
}

function emptySurfaceMap(template, activityId, alloc) {
  const map = clone(template);
  for (const key of ["ButtonMapId", "Id-", "Id", "DeviceId-"]) delete map[key];
  map["ButtonMapId-"] = alloc.mapId();
  map["ActivityId-"] = Number(activityId);
  map.ButtonMapIdentifier = `${remotePrefix(template)}Activity${activityId}`;
  map.__type = "ActivityButtonMap";
  map.Buttons = [];
  map.Sequences = [];
  if ("DateModified" in map) map.DateModified = harmonyDate();
  return map;
}

/** Copy an activity's fullest existing remote map onto any remote surface
    carried by other activities that this activity lacks. Activities with no
    remote map to copy from are left untouched. */
export function autoMapMissingSurfaces(graph, activityId, alloc = createAllocator(graph)) {
  const id = text(activityId);
  const ownMaps = mapsOf(graph, id).filter(isActivityMap);
  const donors = ownMaps.filter((m) => !isKeyboardHidActivityMap(m));
  if (!donors.length) return { created: [], donor: null };
  const donor = donors.reduce((best, m) => (each(m.Buttons).length > each(best.Buttons).length ? m : best));
  const own = new Set(ownMaps.map(surfaceKey));
  const ids = activityIdSet(graph);
  const created = [];
  for (const template of each(graph?.mapList?.ButtonMaps)) {
    const key = surfaceKey(template);
    if (!isActivityMap(template) || isKeyboardHidActivityMap(template) || !key || own.has(key) || !remotePrefix(template)) continue;
    if (!ids.has(normalizedId(template["ActivityId-"])) || text(template["ActivityId-"]) === id) continue;
    own.add(key);
    const map = emptySurfaceMap(template, id, alloc);
    const fallback = SURFACE_KEYS.some((k) => map[k] == null) ? surfaceTemplate(graph, remotePrefix(template)) : null;
    for (const k of SURFACE_KEYS) if (map[k] == null && fallback?.[k] != null) map[k] = fallback[k];
    const slots = new Set();
    for (const raw of each(donor.Buttons)) {
      if (!isObj(raw)) continue;
      if (typeOf(raw).includes("SoftRemoteButton")) {
        const idx = isObj(raw.MenuItem) ? raw.MenuItem.IndexInMenu : null;
        if (typeof idx === "number" && Number.isInteger(idx) && idx >= 0) {
          const slot = `${raw.FunctionGroupType === 2 ? "pad" : "soft"}:${idx}`;
          if (slots.has(slot)) continue;
          slots.add(slot);
        }
      }
      const button = clone(raw);
      button.ButtonId = alloc.id();
      if (/^Activity\.-?\d+$/.test(text(button.MenuItem?.MenuName))) button.MenuItem.MenuName = `Activity.${id}`;
      map.Buttons.push(button);
    }
    map.Sequences = clone(each(donor.Sequences));
    created.push(map);
  }
  return { created, donor: created.length ? donor : null };
}

/** Fixes for the issues, each with the exact list of what it changes. */
export function planFixes(graph, issues, activityId) {
  const wanted = new Set(issues.filter((i) => i.fix && i.blocks).map((i) => i.fix));
  const id = text(activityId);
  const activity = each(graph.activityList?.Activities).find((a) => text(a?.["Id-"]) === id);
  const maps = mapsOf(graph, id).filter(isActivityMap);
  const plans = [];
  const PRUNES = new Set(["missing-devices", "stale-shortcuts", "sequences"]);
  const plan = (fix, label, changes, other = false) => {
    if (!wanted.has(fix) || !changes.length) return;
    plans.push({ id: fix, label, changes: PRUNES.has(fix) ? [...changes, "Any activity-map button left with nothing to do is removed"] : changes, other });
  };
  plan("missing-devices", "Remove what names missing devices", missingDeviceReferences(graph), missingDeviceReferences(graph).some((c) => !c.startsWith(`${activityName(activity)}:`)));
  plan("orphans", "Remove maps of deleted activities", orphanList(graph), OTHER);
  plan("stale-shortcuts", "Clear shortcuts to deleted activities", shortcutList(graph), OTHER);
  const seq = sequenceList(clone(graph));
  plan("sequences", "Repair sequence presses", seq, issues.some((i) => i.rule === "missing-sequence" && i.other));
  const fnMissing = issues.filter((i) => i.rule === "function-missing").map((i) => i.activityId);
  plan("function-maps", "Add control-group maps", fnMissing.map((a) => `Add control groups for activity ${a}, built from its devices`), fnMissing.some((a) => a !== id));
  if (activity) {
    plan("name", "Rename the activity", [`Rename “${text(activity.Name)}” to “${uniqueName(graph, activity.Name || "New activity", id)}”`]);
    plan("remote-ids", "Give maps and buttons IDs", maps.filter(isActivityMap).filter((m) => !positive(m["ButtonMapId-"]) || each(m.Buttons).some((b) => isObj(b) && !positive(b.ButtonId)))
      .map((m) => `${text(m.ButtonMapIdentifier)}: new IDs for the map or its buttons`));
    plan("button-state", "Turn buttons on", maps.filter(isActivityMap).filter((m) => each(m.Buttons).some((b) => isObj(b) && Number(b.ButtonState) !== 1))
      .map((m) => `${text(m.ButtonMapIdentifier)}: set ${each(m.Buttons).filter((b) => isObj(b) && Number(b.ButtonState) !== 1).length} button(s) to on`));
    plan("map-identity", "Correct map names and remote IDs", maps.filter((m) => text(m.ButtonMapIdentifier).match(/Activity(-?\d+)$/)?.[1] !== id ||
      SURFACE_KEYS.some((k) => m[k] == null)).map((m) => `${text(m.ButtonMapIdentifier) || "unnamed map"}: name it ${remotePrefix(m) || "16414"}Activity${id} and copy missing remote IDs from another map of that remote`));
    plan("empty-buttons", "Remove buttons that do nothing", maps.filter((m) => each(m.Buttons).some((b) => isObj(b) && !hasAction(b)))
      .map((m) => `${text(m.ButtonMapIdentifier)}: remove ${each(m.Buttons).filter((b) => isObj(b) && !hasAction(b)).length} button(s) with no action`));
    const surfaces = issues.filter((i) => i.rule === "surface-missing").map((i) => i.message.match(/remote (\S+),/)?.[1]).filter(Boolean);
    plan("surfaces", "Add missing remote maps", surfaces.map((s) => `Add an empty map for remote ${s}`));
    const kb = [];
    if (wanted.has("keyboard")) {
      const roles = each(activity.Roles);
      const keyboard = new Set(roles.filter((r) => typeOf(r).includes("KeyboardTextEntryActivityRole")).map((r) => text(r["DeviceId-"])));
      for (const dev of new Set(roles.map((r) => text(r?.["DeviceId-"])))) {
        if (!keyboard.has(dev) && isBluetoothKeyboard(graph, dev)) { kb.push(`Add a keyboard job for ${deviceLabel(graph, dev)}`); keyboard.add(dev); }
      }
      const hid = mapsOf(graph, id).filter(isKeyboardHidActivityMap);
      if (keyboard.size && !hid.length) kb.push(`Add keyboard map 16420Activity${id}`);
      if (keyboard.size && hid.length > 1) kb.push(`Remove ${hid.length - 1} extra keyboard map(s)`);
      if (!keyboard.size && hid.length) kb.push(`Remove keyboard map 16420Activity${id}: no device has the keyboard job`);
    }
    plan("keyboard", "Set up the Bluetooth keyboard", kb);
  }
  return plans;
}

/** Apply the chosen fixes to `graph` (in place). `alloc` from createAllocator. */
export function applyFixes(graph, fixIds, activityId, alloc = createAllocator(graph)) {
  const fixes = new Set(fixIds);
  const id = text(activityId);
  const activity = each(graph.activityList.Activities).find((a) => text(a?.["Id-"]) === id);
  const touched = new Set();
  if (fixes.has("missing-devices")) removeMissingDevices(graph);
  if (fixes.has("stale-shortcuts")) shortcutList(graph, true);
  if (fixes.has("orphans")) removeOrphans(graph);
  if (activity) {
    if (fixes.has("name")) activity.Name = activity.ActivityDisplayName = uniqueName(graph, activity.Name || "New activity", id);
    if (fixes.has("keyboard")) {
      const roles = Array.isArray(activity.Roles) ? activity.Roles : (activity.Roles = []);
      const keyboard = new Set(roles.filter((r) => typeOf(r).includes("KeyboardTextEntryActivityRole")).map((r) => text(r["DeviceId-"])));
      for (const source of [...roles]) {
        const dev = text(source?.["DeviceId-"]);
        if (keyboard.has(dev) || !isBluetoothKeyboard(graph, dev)) continue;
        keyboard.add(dev);
        roles.push({ "DeviceId-": source["DeviceId-"], __type: "KeyboardTextEntryActivityRole", PowerOffOrder: source.PowerOffOrder ?? 0,
          "Id-": alloc.id(), NextDevicePowerOnDelay: source.NextDevicePowerOnDelay ?? null, PowerOnOrder: source.PowerOnOrder ?? 0, SelectedInput: null });
      }
      const hid = mapsOf(graph, id).filter(isKeyboardHidActivityMap);
      const drop = keyboard.size ? hid.slice(1) : hid;
      graph.mapList.ButtonMaps = graph.mapList.ButtonMaps.filter((m) => !drop.includes(m));
      if (keyboard.size && !hid.length) {
        const source = mapsOf(graph, id).find((m) => /^16414Activity/.test(text(m.ButtonMapIdentifier))) ?? mapsOf(graph, id)[0];
        const made = composeKeyboardHidMap({ activityId: id, deviceId: [...keyboard][0], config: graph, sourceMap: source, alloc });
        if (made) {
          made.Buttons = made.Buttons.filter(hasAction);
          graph.mapList.ButtonMaps.push(made);
        }
      }
    }
    if (fixes.has("surfaces")) {
      const own = new Set(mapsOf(graph, id).filter(isActivityMap).map(surfaceKey));
      const ids = activityIdSet(graph);
      for (const m of [...graph.mapList.ButtonMaps]) {
        const key = surfaceKey(m);
        if (!isActivityMap(m) || isKeyboardHidActivityMap(m) || !key || own.has(key) || !remotePrefix(m)) continue;
        if (!ids.has(normalizedId(m["ActivityId-"])) || text(m["ActivityId-"]) === id) continue;
        own.add(key);
        graph.mapList.ButtonMaps.push(emptySurfaceMap(m, id, alloc));
      }
    }
    for (const map of mapsOf(graph, id).filter(isActivityMap)) {
      if (fixes.has("map-identity")) {
        const prefix = remotePrefix(map) || text(map.ButtonMapIdentifier).replace(/Activity-?\d*$/, "") || "16414";
        map.ButtonMapIdentifier = `${prefix}Activity${id}`;
        for (const b of each(map.Buttons)) if (/^Activity\.-?\d+$/.test(text(b?.MenuItem?.MenuName))) b.MenuItem.MenuName = `Activity.${id}`;
        const template = surfaceTemplate(graph, prefix);
        for (const key of SURFACE_KEYS) if (map[key] == null && template?.[key] != null) map[key] = template[key];
        touched.add(map);
      }
      if (fixes.has("remote-ids")) {
        if (!positive(map["ButtonMapId-"])) map["ButtonMapId-"] = positive(map.ButtonMapId) ? Number(map.ButtonMapId) : alloc.mapId();
        delete map.ButtonMapId;
        for (const b of each(map.Buttons)) if (isObj(b) && !positive(b.ButtonId)) b.ButtonId = alloc.id();
        if (!Array.isArray(map.Sequences)) map.Sequences = [];
        touched.add(map);
      }
      if (fixes.has("button-state")) for (const b of each(map.Buttons)) if (isObj(b)) b.ButtonState = 1;
      if (fixes.has("empty-buttons") && Array.isArray(map.Buttons)) map.Buttons = map.Buttons.filter((b) => !isObj(b) || hasAction(b));
    }
  }
  if (fixes.has("sequences")) sequenceList(graph, true);
  if (fixes.has("function-maps")) {
    const have = new Set(each(graph.functionList.FunctionMaps).filter(isActivityFunctionMap).map((m) => normalizedId(m["ActivityId-"])));
    for (const a of each(graph.activityList.Activities)) {
      if (!have.has(normalizedId(a?.["Id-"]))) graph.functionList.FunctionMaps.push(composeFunctionMap(graph, a));
    }
  }
  // A fix that cleared an action can leave an activity-map button with none,
  // which stops the paired remote (#250); root maps keep theirs (Logitech).
  if (["missing-devices", "stale-shortcuts", "sequences"].some((f) => fixes.has(f))) {
    for (const map of each(graph.mapList.ButtonMaps)) {
      if (isActivityMap(map) && Array.isArray(map.Buttons)) map.Buttons = map.Buttons.filter((b) => !isObj(b) || hasAction(b));
    }
  }
  for (const map of touched) if ("DateModified" in map) map.DateModified = harmonyDate();
  return graph;
}
