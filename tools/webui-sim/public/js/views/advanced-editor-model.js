/* The advanced editor's model (docs/ADVANCED_EDITOR_REBUILD.md §8.2 as
   corrected by the adversarial review, B2): one draft of the selected
   activity's three slices (its Activity, its button maps, its control-group
   map), dirty state derived from that draft, and a save that rebases onto a
   freshly read config. Pure apart from the injected `hub` and `api`.

   Save always returns a typed result, never nothing:
     saved     { kind, revision, unknown?, unchanged?, message }
     blocked   { kind, reason, issues, plans }       nothing was sent
     conflict  { kind, changes }                     this activity changed on the hub
     busy      { kind, retryAfter, message }         the hub said try again; edits kept
     unknown   { kind, outcome: "unchanged"|"changed", message }  no answer; never resent
     error     { kind, message }                                                      */

import { LOW_MEMORY_MESSAGE } from "../api.js";
import { cloneJsonResource as clone, commandAction, createAllocator, deleteActivityResources } from "../wizard-model.js";
import { favoritesRole } from "./favorites-model.js";
import { ACTION_FIELDS, activityName, applyFixes, carrySequence, checkGraph, deviceLabel, isActivityFunctionMap, planFixes, remotePrefix, text, typeOf, uniqueName } from "./advanced-editor-rules.js";

export const BODY_LIMIT = 2 * 1024 * 1024;
const NEW_ID = "new";
const RESOURCES = [
  ["activityList", "ActivityList"],
  ["mapList", "MapList"],
  ["functionList", "FunctionList"],
];

/** Key-sorted JSON, so two copies of the same data compare equal whatever
    order the hub wrote their keys in. */
export function canonical(value) {
  if (Array.isArray(value)) return `[${value.map(canonical).join(",")}]`;
  if (value && typeof value === "object") {
    return `{${Object.keys(value).sort().map((k) => `${JSON.stringify(k)}:${canonical(value[k])}`).join(",")}}`;
  }
  return JSON.stringify(value ?? null);
}

/** The selected activity's three slices in `config`, as the editor holds them. */
export function slicesOf(config, id) {
  const activity = (config?.activityList?.Activities ?? []).find((a) => text(a?.["Id-"]) === text(id)) ?? null;
  const maps = (config?.mapList?.ButtonMaps ?? []).filter((m) => m && text(m["ActivityId-"]) === text(id));
  const fn = (config?.functionList?.FunctionMaps ?? []).find((m) => isActivityFunctionMap(m) && text(m["ActivityId-"]) === text(id)) ?? null;
  return { activity, maps, fn };
}

export function snapshot(config, id) {
  const s = slicesOf(config, id);
  return s.activity ? canonical(s) : "";
}

/** The three lists with `slices` in place of activity `id`'s (shared, not cloned:
    for checking only). A new activity goes on the end. */
export function compose(config, slices, id) {
  const acts = config?.activityList?.Activities ?? [];
  const maps = config?.mapList?.ButtonMaps ?? [];
  const fns = config?.functionList?.FunctionMaps ?? [];
  const mine = (m) => m && text(m["ActivityId-"]) === text(id);
  const at = acts.findIndex((a) => text(a?.["Id-"]) === text(id));
  const fav = slices.activity?.IsTuningDefault === true ? favoritesRole(slices.activity) : null;
  const clearOther = (a) => (fav && text(a?.["Id-"]) !== text(id) && favoritesRole(a)?.deviceId === fav.deviceId && a?.IsTuningDefault === true
    ? { ...a, IsTuningDefault: false }
    : a);
  const nextActs = at < 0 ? [...acts.map(clearOther), slices.activity] : acts.map((a, i) => (i === at ? slices.activity : clearOther(a)));
  const firstMap = maps.findIndex(mine);
  const kept = maps.filter((m) => !mine(m));
  const nextMaps = firstMap < 0 ? [...kept, ...slices.maps]
    : [...kept.slice(0, maps.slice(0, firstMap).filter((m) => !mine(m)).length), ...slices.maps,
      ...kept.slice(maps.slice(0, firstMap).filter((m) => !mine(m)).length)];
  const fnAt = fns.findIndex((m) => isActivityFunctionMap(m) && text(m["ActivityId-"]) === text(id));
  let nextFns = fns.filter((m, i) => i !== fnAt || !slices.fn);
  if (slices.fn) nextFns = fnAt < 0 ? [...fns, slices.fn] : fns.map((m, i) => (i === fnAt ? slices.fn : m));
  return {
    ...config,
    activityList: { ...(config?.activityList ?? {}), Activities: nextActs },
    mapList: { ...(config?.mapList ?? {}), ButtonMaps: nextMaps },
    functionList: { ...(config?.functionList ?? {}), FunctionMaps: nextFns },
  };
}

/* Every id the draft carries that the hub didn't have for this activity when
   it was opened is issued again against the config being saved onto: another
   client may have taken it since (review B2). */
const ID_KEYS = new Set(["Id-", "ButtonId", "ButtonMapId-"]);

function idsIn(value, out = new Set()) {
  if (Array.isArray(value)) value.forEach((v) => idsIn(v, out));
  else if (value && typeof value === "object") {
    for (const [k, v] of Object.entries(value)) {
      if ((ID_KEYS.has(k) || k === "SequenceId") && v != null) out.add(`${k}:${text(v)}`);
      else idsIn(v, out);
    }
  }
  return out;
}

export function reallocate(slices, baseSlices, fresh, isNew) {
  const known = isNew ? new Set() : idsIn(baseSlices);
  const alloc = createAllocator({ fresh, slices });
  const out = clone(slices);
  const oldId = text(out.activity["Id-"]);
  let id = oldId;
  if (isNew || !known.has(`Id-:${oldId}`)) {
    id = String(alloc.id());
    out.activity["Id-"] = Number(id);
  }
  const walk = (value) => {
    if (Array.isArray(value)) value.forEach(walk);
    else if (value && typeof value === "object") {
      for (const [k, v] of Object.entries(value)) {
        if (ID_KEYS.has(k) && value !== out.activity && v != null && Number(v) > 0 && !known.has(`${k}:${text(v)}`)) {
          value[k] = k === "ButtonMapId-" ? alloc.mapId() : alloc.id();
        } else walk(v);
      }
    }
  };
  walk(out.activity.Roles);
  for (const map of out.maps) {
    walk(map);
    const renamed = new Map();
    for (const s of Array.isArray(map.Sequences) ? map.Sequences : []) {
      if (s?.SequenceId != null && !known.has(`SequenceId:${text(s.SequenceId)}`)) {
        const next = alloc.id();
        renamed.set(text(s.SequenceId), next);
        s.SequenceId = next;
      }
    }
    for (const b of Array.isArray(map.Buttons) ? map.Buttons : []) {
      for (const f of ACTION_FIELDS) {
        const a = b?.[f];
        if (typeOf(a).includes("ButtonSequenceAction") && renamed.has(text(a.SequenceId))) a.SequenceId = renamed.get(text(a.SequenceId));
      }
    }
  }
  if (id !== oldId) {
    const swap = (s) => text(s).replace(/Activity-?\d+$/, `Activity${id}`);
    for (const map of out.maps) {
      map["ActivityId-"] = Number(id);
      map.ButtonMapIdentifier = swap(map.ButtonMapIdentifier);
      for (const b of map.Buttons ?? []) if (/^Activity\.-?\d+$/.test(text(b?.MenuItem?.MenuName))) b.MenuItem.MenuName = `Activity.${id}`;
    }
    if (out.fn) {
      out.fn["ActivityId-"] = Number(id);
      out.fn.UIModeName = text(out.fn.UIModeName).replace(/\d+$/, id) || `Functions.UserConfigurator.${id}`;
    }
  }
  return { slices: out, id };
}

/** The line under Save while the hub asks for a moment: a hub that has just
    booted says so (its save service starts about a minute after the web
    page answers); any other 503 is a busy hub. */
export function waitMessage(seconds, starting) {
  return `${starting ? "The hub is still starting. Try" : "The hub is busy; try"} again in ${seconds} seconds. Nothing was saved; your changes are still here.`;
}

/** `words` with one full stop at the end: a hub message may bring its own. */
const withStop = (words) => {
  const trimmed = words.trimEnd();
  return /[.!?]$/.test(trimmed) ? trimmed : `${trimmed}.`;
};

/** The hub's answer, sorted into what the editor can do about it (review M3). */
export function classifyError(error) {
  const status = Number(error?.status ?? 0);
  const message = text(error?.message);
  if (status === 409) return { kind: "conflict" };
  // 507: refused before anything was written for lack of free memory.
  // The message is the canonical one (what to do next), not the hub's
  // wording of the moment; the draft stays put either way.
  if (status === 507) return { kind: "error", message: LOW_MEMORY_MESSAGE };
  // 503 with "starting": false: the hub's save service is not running at
  // all. 500 with restartNeeded: the hub's engine is not coming back from
  // its last reload and the hub has to be restarted (the plugin's one answer
  // once its limit has passed; until then it says "still loading", the busy
  // case below). Waiting won't help with either, so what the hub says to do
  // is shown as it is: no countdown to another try.
  if (message && ((status === 503 && error?.data?.starting === false) || error?.data?.restartNeeded === true)) {
    return { kind: "error", message: message.replace(/\.$/, "") };
  }
  if (status === 503 || (status === 500 && /still loading its last change/i.test(message)) || error?.data?.busy) {
    const retry = Number(error?.retryAfter ?? error?.data?.retryAfter);
    const sorted = { kind: "busy", retryAfter: Number.isFinite(retry) && retry > 0 ? retry : status === 500 ? 60 : 20 };
    if (status === 503 && error?.data?.starting === true) sorted.starting = true;
    return sorted;
  }
  if (status === 0 || status === 499 || status === 502 || status === 504 || error?.data?.pending) return { kind: "unknown" };
  return { kind: "error", message: message || `HTTP ${status}` };
}

/* What another writer changed in this activity, in words (for the conflict). */
export function describeChanges(before, after) {
  const out = [];
  if (!after.activity) return ["The activity was deleted on the hub."];
  if (canonical(before.activity) !== canonical(after.activity)) {
    for (const key of new Set([...Object.keys(before.activity ?? {}), ...Object.keys(after.activity)])) {
      if (key === "DateModified") continue;
      if (canonical(before.activity?.[key]) !== canonical(after.activity[key])) out.push(`${key} changed`);
    }
  }
  const ids = (s) => new Map(s.maps.map((m) => [text(m.ButtonMapIdentifier), canonical(m)]));
  const a = ids(before);
  const b = ids(after);
  for (const [k, v] of b) if (!a.has(k)) out.push(`Map ${k} was added`); else if (a.get(k) !== v) out.push(`Map ${k} changed`);
  for (const k of a.keys()) if (!b.has(k)) out.push(`Map ${k} was removed`);
  if (canonical(before.fn) !== canonical(after.fn)) out.push("Control groups changed");
  return out.length ? out : ["Something in this activity changed"];
}

/**
 * createModel({ hub, api }) — hub: { config(), refresh(), reload() }
 * (refresh/reload resolve once the newest config is in hub.config());
 * api: { saveActivity(payload) }.
 */
export function createModel({ hub, api }) {
  const m = {
    id: "",
    isNew: false,
    base: null, // { slices, canon, revision }
    draft: null,
    canon: "",
    version: 0,
    jsonError: "",
    alloc: null,
  };

  function ready() {
    const c = hub.config();
    return Boolean(c && typeof c.revision === "string" && c.activityList && c.mapList && c.functionList && c.deviceList);
  }

  m.ready = ready;

  m.open = (id) => {
    const config = hub.config();
    const slices = slicesOf(config, id);
    if (!slices.activity) return false;
    m.id = text(id);
    m.isNew = false;
    m.base = { slices: clone(slices), canon: canonical(slices), revision: config.revision };
    m.draft = clone(slices);
    m.canon = m.base.canon;
    m.jsonError = "";
    m.alloc = createAllocator(config);
    m.version += 1;
    return true;
  };

  m.close = () => {
    m.id = "";
    m.base = null;
    m.draft = null;
    m.jsonError = "";
  };

  /** Duplicate the open activity into a new draft. Its ids are issued at
      save time; the name gets " (2)" and so on until it's unique. */
  m.duplicate = () => {
    if (!m.draft) return false;
    const config = hub.config();
    // Ids good for checking now; Save issues them again (isNew).
    const { slices: copy, id } = reallocate(m.draft, null, config, true);
    copy.activity.Name = copy.activity.ActivityDisplayName = uniqueName(compose(config, copy, id), m.draft.activity.Name, id);
    copy.activity.ActivityOrder = (config.activityList.Activities ?? []).length;
    copy.activity.IsDefault = false;
    copy.activity.State = 0;
    m.id = id;
    m.isNew = true;
    m.base = { slices: { activity: null, maps: [], fn: null }, canon: "", revision: config.revision };
    m.draft = copy;
    m.canon = "";
    m.version += 1;
    return true;
  };

  m.dirty = () => Boolean(m.draft) && (m.isNew || canonical(m.draft) !== m.canon || Boolean(m.jsonError));

  /** Change the draft through `fn(draft)`; every edit goes through here. */
  m.apply = (fn) => {
    if (!m.draft) return;
    fn(m.draft, m.alloc);
    m.version += 1;
  };

  m.discard = () => {
    if (m.isNew || !m.base) {
      m.close();
      return;
    }
    m.draft = clone(m.base.slices);
    m.jsonError = "";
    m.version += 1;
  };

  /** The graph as it would be saved onto the config the shell has now (checking only). */
  m.preview = () => compose(hub.config(), m.draft, m.id);
  m.issues = () => (m.draft && ready()
    ? checkGraph(m.preview(), { activityId: m.id, oldMapList: hub.config().mapList })
    : []);

  function build(fresh, fixes) {
    const { slices, id } = reallocate(m.draft, m.base.slices, fresh, m.isNew);
    const graph = clone(compose(fresh, slices, id));
    const preFix = fixes.length ? {
      activityList: canonical(graph.activityList),
      mapList: canonical(graph.mapList),
      functionList: canonical(graph.functionList),
    } : null;
    if (fixes.length) applyFixes(graph, fixes, id, createAllocator(graph));
    const changed = {
      activityList: m.isNew || canonical(slices.activity) !== canonical(m.base.slices.activity) ||
        Boolean(preFix && canonical(graph.activityList) !== preFix.activityList),
      mapList: (m.isNew ? slices.maps.length > 0 : canonical(slices.maps) !== canonical(m.base.slices.maps)) ||
        Boolean(preFix && canonical(graph.mapList) !== preFix.mapList),
      functionList: (m.isNew ? Boolean(slices.fn) : canonical(slices.fn) !== canonical(m.base.slices.fn)) ||
        Boolean(preFix && canonical(graph.functionList) !== preFix.functionList),
    };
    return { graph, id, changed, issues: checkGraph(graph, { activityId: id, oldMapList: fresh.mapList }) };
  }

  const changedOnHub = (fresh) => !m.isNew && snapshot(fresh, m.id) !== m.base.canon;

  function conflict(fresh) {
    return { kind: "conflict", changes: describeChanges(m.base.slices, slicesOf(fresh, m.id)) };
  }

  async function reread() {
    try {
      await hub.reload();
    } catch (_) {
      // hub.config() stays null or old; the caller says it can't tell.
    }
    return hub.config();
  }

  async function finish(id, extra = {}) {
    const config = await reread();
    if (config && slicesOf(config, id).activity) {
      m.open(id);
    } else {
      m.close();
    }
    return { kind: "saved", revision: config?.revision ?? "", ...extra };
  }

  /**
   * Save the draft. `fixes`: fix ids the user confirmed (Fix and save).
   * The caller flushes the JSON view first (it is synchronous).
   */
  m.save = async ({ syncRemote = false, fixes = [] } = {}) => {
    if (!m.draft) return { kind: "error", message: "No activity is open." };
    if (m.jsonError) return { kind: "blocked", reason: `Fix the JSON on the Expert tab first: ${m.jsonError}`, issues: [], plans: [] };
    let fresh;
    try {
      await hub.refresh();
      fresh = hub.config();
    } catch (error) {
      return { kind: "error", message: `Couldn't read the hub before saving: ${text(error?.message) || "no answer"}. Nothing was saved; your changes are still here.` };
    }
    if (!fresh || !ready()) return { kind: "error", message: "The hub's setup isn't loaded yet. Nothing was saved; try again in a moment." };
    if (changedOnHub(fresh)) return conflict(fresh);
    let built = build(fresh, fixes);
    const blocked = () => {
      const blocking = built.issues.filter((i) => i.blocks);
      const kinds = new Set(blocking.map((i) => i.rule)).size;
      return blocking.length ? {
        kind: "blocked",
        reason: blocking.length === 1 ? blocking[0].message
          : `${blocking[0].message} (${blocking.length} problems of ${kinds} kind${kinds === 1 ? "" : "s"}; they're listed above.)`,
        issues: blocking,
        plans: planFixes(built.graph, blocking, built.id),
      } : null;
    };
    if (blocked()) return blocked();
    const enc = new TextEncoder();
    const sizeOf = (value) => enc.encode(JSON.stringify(value)).length;
    const anyChanged = (changed) => changed.activityList || changed.mapList || changed.functionList || syncRemote;
    const payloadOf = ({ graph, changed }, revision) => {
      const out = { baseRevision: revision };
      for (const [key] of RESOURCES) if (changed[key]) out[key] = graph[key];
      out.syncRemote = syncRemote;
      return out;
    };
    const overLimitReason = (p) => {
      const bytes = sizeOf(p);
      if (bytes <= BODY_LIMIT) return "";
      const sent = RESOURCES
        .filter(([key]) => p[key] !== undefined)
        .map(([key, label]) => ({ label, bytes: sizeOf(p[key]) }));
      const over = sent.filter((r) => r.bytes > BODY_LIMIT);
      const limit = `${BODY_LIMIT / 1024} KB (${BODY_LIMIT / 1024 / 1024} MiB)`;
      if (over.length === 1 || sent.length === 1) {
        const r = over[0] ?? sent[0];
        const kb = Math.ceil((over.length ? r.bytes : bytes) / 1024);
        return `${r.label} is ${kb} KB, over the ${limit} the hub accepts. Nothing was sent.`;
      }
      if (over.length > 1) {
        const list = over.map((r) => `${r.label} (${Math.ceil(r.bytes / 1024)} KB)`).join(" and ");
        return `${list} are over the ${limit} the hub accepts. Nothing was sent.`;
      }
      const list = sent.map((r) => `${r.label} ${Math.ceil(r.bytes / 1024)} KB`).join(", ");
      return `This save (${list}) is ${Math.ceil(bytes / 1024)} KB, over the ${limit} the hub accepts. Nothing was sent.`;
    };
    if (!anyChanged(built.changed)) {
      return { kind: "saved", revision: fresh.revision, unchanged: true, message: "No changes to save." };
    }
    let payload = payloadOf(built, fresh.revision);
    const overLimit = overLimitReason(payload);
    if (overLimit) {
      return { kind: "blocked", reason: overLimit, issues: [], plans: [] };
    }
    let retried = false;
    for (;;) {
      try {
        const result = await api.saveActivity(payload);
        return await finish(built.id, { message: text(result?.message) });
      } catch (error) {
        const sorted = classifyError(error);
        if (sorted.kind === "conflict" && !retried) {
          retried = true;
          fresh = await reread();
          if (!fresh) return { kind: "error", message: "The hub changed meanwhile and couldn't be read again. Nothing was saved; your changes are still here." };
          if (changedOnHub(fresh)) return conflict(fresh);
          built = build(fresh, fixes);
          if (blocked()) return blocked();
          if (!anyChanged(built.changed)) {
            return { kind: "saved", revision: fresh.revision, unchanged: true, message: "No changes to save." };
          }
          payload = payloadOf(built, fresh.revision);
          const retryLimit = overLimitReason(payload);
          if (retryLimit) return { kind: "blocked", reason: retryLimit, issues: [], plans: [] };
          continue;
        }
        if (sorted.kind === "conflict") {
          fresh = await reread();
          return fresh ? conflict(fresh) : { kind: "error", message: "Another change reached the hub first." };
        }
        if (sorted.kind === "busy") {
          return { kind: "busy", retryAfter: sorted.retryAfter, starting: Boolean(sorted.starting), message: waitMessage(sorted.retryAfter, sorted.starting) };
        }
        if (sorted.kind === "unknown") return judgeUnknown(built);
        if (Number(error?.status) === 507) {
          return { kind: "error", message: `${LOW_MEMORY_MESSAGE} Your changes are still here.` };
        }
        return { kind: "error", message: `Not saved: ${withStop(sorted.message)} Your changes are still here.` };
      }
    }
  };

  /* No answer (timeout, 504, lost connection): look at what the hub has, the
     way map-save.js does, and never send it again by itself. */
  async function judgeUnknown(built) {
    const after = await reread();
    if (!after) return { kind: "unknown", outcome: "unknown", message: "No answer from the hub, and it can't be read now. Reload in a minute to see whether it saved; your changes are still here." };
    const sent = canonical(slicesOf(built.graph, built.id));
    if (snapshot(after, built.id) === sent) return finish(built.id, { unknown: true, message: "Saved (the hub was slow to answer)." });
    if (m.isNew ? !slicesOf(after, built.id).activity : snapshot(after, m.id) === m.base.canon) {
      return { kind: "unknown", outcome: "unchanged", message: "Not saved; your changes are still here. The hub may still be busy: wait a minute before you save again." };
    }
    return { kind: "unknown", outcome: "changed", message: "Another client changed this activity while the hub was busy. Your changes are still here; review the differences before you save." };
  }

  /** Take the hub's copy after a conflict: the draft is replaced. */
  m.useHub = () => {
    const id = m.isNew ? "" : m.id;
    if (id && m.open(id)) return true;
    m.close();
    return false;
  };

  /** Keep the draft and treat the hub's current copy as the new base, so the
      next Save overwrites it (the user reviewed the differences). */
  m.keepMine = () => {
    const config = hub.config();
    if (!m.isNew) {
      const slices = slicesOf(config, m.id);
      if (!slices.activity) return false;
      m.base = { slices: clone(slices), canon: canonical(slices), revision: config.revision };
      m.canon = m.base.canon;
    }
    m.version += 1;
    return true;
  };

  /* -- Graph-wide operations: each one saves the whole graph on its own, on a
     freshly read config, and retries once after a 409 like the wizard. -- */

  async function graphSave(make) {
    for (let attempt = 0; attempt < 2; attempt += 1) {
      let fresh;
      try {
        await (attempt ? hub.reload() : hub.refresh());
        fresh = hub.config();
      } catch (error) {
        return { kind: "error", message: `Couldn't read the hub: ${text(error?.message)}` };
      }
      if (!fresh) return { kind: "error", message: "Couldn't read the hub." };
      const graph = make(fresh);
      if (!graph) return { kind: "error", message: "Nothing to change." };
      try {
        await api.saveActivity({ baseRevision: fresh.revision, activityList: graph.activityList, mapList: graph.mapList, functionList: graph.functionList });
        await reread();
        return { kind: "saved" };
      } catch (error) {
        const sorted = classifyError(error);
        if (sorted.kind === "conflict" && attempt === 0) continue;
        if (sorted.kind === "busy") return { kind: "busy", retryAfter: sorted.retryAfter, message: `The hub is busy; try again in ${sorted.retryAfter} seconds.` };
        if (sorted.kind === "unknown") {
          const after = await reread();
          return after && make.check?.(after)
            ? { kind: "saved", unknown: true }
            : { kind: "unknown", outcome: "unchanged", message: "No answer from the hub. Reload in a minute to see whether it changed." };
        }
        return { kind: sorted.kind === "conflict" ? "conflict" : "error", message: sorted.message ?? "Another change reached the hub first.", changes: [] };
      }
    }
    return { kind: "error", message: "The hub kept changing; try again." };
  }

  /** What deleting `id` also changes in other activities (shortcuts). */
  m.deletePlan = (id) => {
    const config = hub.config();
    const changes = [];
    for (const map of config?.mapList?.ButtonMaps ?? []) {
      if (text(map?.["ActivityId-"]) === text(id)) continue;
      for (const b of map?.Buttons ?? []) for (const f of ACTION_FIELDS) {
        if (text(b?.[f]?.["ActivityId-"]) === text(id)) changes.push(`${text(b.ButtonKey || b.TextOnRemote) || "A button"} on ${text(map.ButtonMapIdentifier)} stops starting it`);
      }
    }
    return changes;
  };

  m.deleteActivity = async (id) => {
    const make = (fresh) => (slicesOf(fresh, id).activity ? deleteActivityResources(fresh, id) : null);
    make.check = (after) => !slicesOf(after, id).activity;
    const result = await graphSave(make);
    if (result.kind === "saved" && text(id) === m.id) m.close();
    return result;
  };

  /** Move an activity one place up (-1) or down (1) in ActivityOrder. */
  m.move = async (id, direction) => {
    if (m.dirty()) return { kind: "blocked", reason: "Save or discard your changes before you change the order.", issues: [], plans: [] };
    const make = (fresh) => {
      const list = clone(fresh.activityList);
      const sorted = [...list.Activities].sort((a, b) => (a.ActivityOrder ?? 0) - (b.ActivityOrder ?? 0));
      const at = sorted.findIndex((a) => text(a["Id-"]) === text(id));
      const to = at + Number(direction);
      if (at < 0 || to < 0 || to >= sorted.length) return null;
      [sorted[at], sorted[to]] = [sorted[to], sorted[at]];
      sorted.forEach((a, i) => { a.ActivityOrder = i; });
      return { activityList: list, mapList: clone(fresh.mapList), functionList: clone(fresh.functionList) };
    };
    const result = await graphSave(make);
    if (result.kind === "saved" && m.id && !m.isNew) m.open(m.id);
    return result;
  };

  return m;
}

export { activityName, NEW_ID };

/* -- Edits the view makes to the draft, and the words it shows for them ----- */

/** Activity Type -> its ActivityGroup (the four kinds Logitech uses). */
export const KIND_GROUPS = { 1: 1, 2: 2, 3: 4, 4: 3 };

const REMOTES = { 16414: "Smart Control", 16417: "Touch screen", 16420: "Keyboard", 16422: "Companion", 16423: "Companion" };

export function surfaceName(map) {
  const prefix = remotePrefix(map);
  return REMOTES[prefix] ?? (prefix ? `Remote ${prefix}` : "Remote");
}

/** What a press does, in words: "Sequence “Netflix” (3 steps)", "LG TV: Mute". */
export function actionLabel(action, map, config) {
  if (!action || typeof action !== "object") return "Nothing";
  const type = typeOf(action);
  if (type.includes("ButtonSequenceAction")) {
    const s = (map?.Sequences ?? []).find((x) => text(x?.SequenceId) === text(action.SequenceId));
    return s ? `Sequence “${text(s.Name) || text(s.SequenceId)}” (${(s.Actions ?? []).length} steps)` : `Sequence ${text(action.SequenceId)}, not in this map`;
  }
  if (type.includes("ButtonActivityAction")) {
    const id = text(action["ActivityId-"]);
    if (id === "-1") return "Power everything off";
    const a = (config?.activityList?.Activities ?? []).find((x) => text(x?.["Id-"]) === id);
    return `Start ${text(a?.Name) || `activity ${id}`}`;
  }
  if (type.includes("ButtonCommandAction")) {
    return `${deviceLabel(config, action["DeviceId-"])}: ${text(action.CommandName) || "command"}`;
  }
  return text(type).replace(/^Button|Action$/g, "") || "Custom action";
}

/* Logitech's event types: soft presses on a screen 0, other presses 1, a
   hold 2, a double press 3 (P06). */
function eventType(map, button, field) {
  if (field === "ButtonLongPressAction") return 2;
  if (field === "ButtonDoublePressAction") return 3;
  return remotePrefix(map) === "16417" && typeOf(button).includes("SoftRemoteButton") ? 0 : 1;
}

/**
 * Set one press of one button. `pick` is null (nothing),
 * { kind: "command", deviceId, command } or { kind: "sequence", sequenceId };
 * a sequence another map of the activity holds comes along (#201).
 * A Smart Control hard-key edit reaches the Touch's map too (P06 #1).
 */
export function setAction(draft, mapIndex, buttonIndex, field, pick, alloc, fromMap = null) {
  const map = draft.maps[mapIndex];
  const button = map?.Buttons?.[buttonIndex];
  if (!button) return false;
  if (!pick) button[field] = null;
  else if (pick.kind === "sequence") {
    if (fromMap && fromMap !== map && !carrySequence(fromMap, map, pick.sequenceId)) return false;
    button[field] = { __type: "ButtonSequenceAction", Order: 0, Id: 0, EventType: eventType(map, button, field), SequenceId: pick.sequenceId };
  } else {
    const previous = button[field] && !typeOf(button[field]).includes("Sequence") ? button[field] : {};
    button[field] = { ...previous, ...commandAction(pick.deviceId, pick.command, eventType(map, button, field)), Id: previous.Id ?? 0 };
  }
  if (remotePrefix(map) === "16414" && typeOf(button).includes("HardRemoteButton")) mirrorToTouch(draft, map, button, alloc);
  return true;
}

const TOUCH_KEYS = new Set(["Blue", "ChannelDown", "ChannelUp", "DVR", "DirectionDown", "DirectionLeft", "DirectionRight",
  "DirectionUp", "Exit", "FastForward", "Green", "Guide", "Info", "Menu", "Pause", "Play", "PrevChannel", "Record",
  "Red", "Rewind", "Select", "Stop", "VolumeDown", "VolumeMute", "VolumeUp", "Yellow"]);

function mirrorToTouch(draft, source, button, alloc) {
  const key = text(button.ButtonKey) === "Dvr" ? "DVR" : text(button.ButtonKey);
  const touch = draft.maps.find((m) => remotePrefix(m) === "16417" && typeOf(m).includes("ActivityButtonMap"));
  if (!TOUCH_KEYS.has(key) || !touch || !Array.isArray(touch.Buttons)) return;
  let twin = touch.Buttons.find((b) => typeOf(b).includes("HardRemoteButton") && text(b.ButtonKey) === key);
  if (!ACTION_FIELDS.some((f) => button[f])) {
    if (twin) touch.Buttons = touch.Buttons.filter((b) => b !== twin);
    return;
  }
  if (!twin) {
    twin = { ButtonId: alloc ? alloc.id() : 0, __type: "HardRemoteButton", FunctionGroupType: 0, ButtonState: 1, ButtonKey: key };
    touch.Buttons.push(twin);
  }
  for (const f of ACTION_FIELDS) {
    const a = button[f];
    twin[f] = a && (!typeOf(a).includes("Sequence") || carrySequence(source, touch, a.SequenceId)) ? structuredClone(a) : null;
  }
}

export function clearSurface(draft, mapIndex) {
  for (const b of draft.maps[mapIndex]?.Buttons ?? []) for (const f of ACTION_FIELDS) if (b) b[f] = null;
}

/* -- Power order (#560) -------------------------------------------------------
   Logitech's configs and the guided editor count PowerOnOrder and
   PowerOffOrder from 1. This editor used to write them from 0, so an
   activity can hold either. Both sort the same way: the editor shows each
   role's place in the order, and writes numbers counting from where the
   activity's own numbers start. */

const orderNumber = (role, key) => Number(role?.[key] ?? 0) || 0;

/** The roles in `key`'s order: by number, equal numbers in list order. */
function rolesInOrder(roles, key) {
  return (roles ?? []).map((r, i) => ({ r, i })).sort((a, b) => orderNumber(a.r, key) - orderNumber(b.r, key) || a.i - b.i);
}

/** What the activity's `key` order counts from: 1 while its lowest number is
    1 or more (a stock activity, or one the guided editor made), 0 only when
    a role already has 0. */
export function orderBase(roles, key) {
  const numbers = (roles ?? []).map((r) => orderNumber(r, key));
  return !numbers.length || Math.min(...numbers) >= 1 ? 1 : 0;
}

/** Each role's place in `key`'s order, 1 for the first, by role index. */
export function rolePositions(roles, key) {
  const places = [];
  rolesInOrder(roles, key).forEach((x, n) => { places[x.i] = n + 1; });
  return places;
}

/** The number a role added at the end of `key`'s order takes. */
export function nextOrder(roles, key) {
  const numbers = (roles ?? []).map((r) => orderNumber(r, key));
  return numbers.length ? Math.max(orderBase(roles, key), ...numbers) + 1 : orderBase(roles, key);
}

/** Move a role one place earlier (-1) or later (1) in PowerOnOrder or
    PowerOffOrder; every role is renumbered in its new order, counting from
    the base the activity already used (orderBase). */
export function moveRole(roles, index, key, direction) {
  const base = orderBase(roles, key);
  const order = rolesInOrder(roles, key);
  const at = order.findIndex((x) => x.i === index);
  const to = at + direction;
  if (at < 0 || to < 0 || to >= order.length) return;
  [order[at], order[to]] = [order[to], order[at]];
  order.forEach((x, n) => { x.r[key] = base + n; });
}

/** What a key's picker offers for one chip: a device's commands, or
    ("seq") the sequences of this map and then the activity's other maps,
    each with the map it comes from. Two sequences with one name show
    their ids. */
export function pickerRows(draft, mapIndex, chip, devices) {
  const map = draft.maps[mapIndex];
  if (chip !== "seq") {
    const device = devices.find((d) => String(d.id) === String(chip));
    return (device?.commands ?? []).map((command) => ({ label: command.name, pick: { kind: "command", deviceId: String(chip), command } }));
  }
  const out = [];
  const seen = new Set();
  for (const from of [map, ...draft.maps.filter((m) => m !== map)]) {
    for (const s of from?.Sequences ?? []) {
      if (s?.SequenceId == null || seen.has(text(s.SequenceId))) continue;
      seen.add(text(s.SequenceId));
      out.push({ name: text(s.Name).trim() || `Sequence ${text(s.SequenceId)}`, id: s.SequenceId, from });
    }
  }
  const count = new Map();
  for (const r of out) count.set(r.name, (count.get(r.name) ?? 0) + 1);
  return out.map((r) => ({ label: count.get(r.name) > 1 ? `${r.name} (${text(r.id)})` : r.name, from: r.from, pick: { kind: "sequence", sequenceId: r.id } }));
}

/** Whether `action` is what `pick` would set. */
export function samePick(action, pick) {
  if (!pick) return !action;
  if (pick.kind === "sequence") return typeOf(action).includes("ButtonSequenceAction") && text(action.SequenceId) === text(pick.sequenceId);
  return typeOf(action).includes("ButtonCommandAction") && text(action["DeviceId-"]) === text(pick.deviceId) && text(action.CommandName) === text(pick.command.name);
}
