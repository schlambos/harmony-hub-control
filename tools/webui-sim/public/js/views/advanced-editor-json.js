/* The advanced editor's expert JSON view (docs/ADVANCED_EDITOR_REBUILD.md
   §8.6, review B5): three panes (the Activity, its button maps, its control
   groups) that apply to the draft as soon as they hold valid JSON. There is
   no "Apply" button and so no text the draft doesn't know about: Save calls
   flush() first, and invalid text blocks Save. Pure: the view owns the DOM. */

import { text } from "./advanced-editor-rules.js";

export const PANES = [
  { id: "activity", label: "The activity", slice: "activity" },
  { id: "maps", label: "Its button maps", slice: "maps" },
  { id: "fn", label: "Its control groups", slice: "fn" },
];

export const show = (value) => JSON.stringify(value ?? null, null, 2);

/** "Line 3, column 7: …" from a JSON.parse error and the text it read. */
export function parseError(source, error) {
  const message = text(error?.message);
  let at = Number(message.match(/position (\d+)/)?.[1]);
  const lc = message.match(/line (\d+) column (\d+)/);
  if (lc) return `Line ${lc[1]}, column ${lc[2]}: ${message.replace(/\s*\(line.*$/, "").replace(/ in JSON at.*$/, "")}`;
  if (!Number.isFinite(at)) at = source.length;
  const before = source.slice(0, at).split("\n");
  return `Line ${before.length}, column ${before[before.length - 1].length + 1}: ${message.replace(/ in JSON at.*$/, "")}`;
}

/** Check one pane's parsed value against the open activity. Returns an
    error string, or "" when it can go into the draft. */
export function checkPane(pane, value, activityId) {
  const id = text(activityId);
  const isObject = (v) => v && typeof v === "object" && !Array.isArray(v);
  if (pane === "activity") {
    if (!isObject(value)) return "The activity must be a JSON object.";
    if (text(value["Id-"]) !== id) return `The activity's Id- must stay ${id}.`;
    return "";
  }
  if (pane === "maps") {
    if (!Array.isArray(value)) return "The button maps must be a JSON list.";
    const bad = value.findIndex((m) => !isObject(m) || text(m["ActivityId-"]) !== id);
    return bad >= 0 ? `Button map ${bad + 1} must be an object with ActivityId- ${id}.` : "";
  }
  if (value === null) return "";
  if (!isObject(value) || !text(value.__type).includes("ActivityFunctionMap") || text(value["ActivityId-"]) !== id) {
    return `The control groups must be an ActivityFunctionMap with ActivityId- ${id}.`;
  }
  return "";
}

/** Parse one pane's text: { value } or { error }. */
export function readPane(pane, source, activityId) {
  let value;
  try {
    value = JSON.parse(source);
  } catch (error) {
    return { error: parseError(source, error) };
  }
  const problem = checkPane(pane, value, activityId);
  return problem ? { error: problem } : { value };
}

/**
 * A debounced JSON editor over the model. `model.apply`, `model.draft`,
 * `model.id`, `model.jsonError` are used. onChange() runs after the draft
 * changed or an error appeared or went.
 */
export function createJsonState(model, { onChange = () => {}, delay = 250, timers = globalThis } = {}) {
  const state = { texts: {}, errors: {}, pending: new Set(), timer: null };

  function refreshError() {
    const first = PANES.find((p) => state.errors[p.id]);
    model.jsonError = first ? `${first.label}: ${state.errors[first.id]}` : "";
  }

  function commit(pane) {
    const read = readPane(pane, state.texts[pane], model.id);
    if (read.error) {
      state.errors[pane] = read.error;
    } else {
      delete state.errors[pane];
      const slice = PANES.find((p) => p.id === pane).slice;
      model.apply((draft) => { draft[slice] = read.value; });
    }
  }

  return {
    state,
    /** The panes' text from the draft, except a pane the user is editing
        or that holds text that isn't valid (review B5). */
    load({ force = false, keep = null } = {}) {
      for (const p of PANES) {
        if (!force && (p.id === keep || state.errors[p.id] || state.pending.has(p.id))) continue;
        state.texts[p.id] = show(model.draft?.[p.slice]);
        if (force) delete state.errors[p.id];
      }
      if (force) {
        state.pending.clear();
        timers.clearTimeout(state.timer);
      }
      refreshError();
      return state.texts;
    },
    input(pane, source) {
      state.texts[pane] = source;
      state.pending.add(pane);
      timers.clearTimeout(state.timer);
      state.timer = timers.setTimeout(() => this.flush(), delay);
    },
    /** Apply everything typed so far, now. Save calls this first. */
    flush() {
      timers.clearTimeout(state.timer);
      const panes = [...state.pending];
      state.pending.clear();
      for (const pane of panes) commit(pane);
      refreshError();
      if (panes.length) onChange();
      return model.jsonError;
    },
    reset(pane) {
      const p = PANES.find((x) => x.id === pane);
      delete state.errors[pane];
      state.pending.delete(pane);
      const base = model.base?.slices?.[p.slice];
      model.apply((draft) => { draft[p.slice] = base === undefined ? draft[p.slice] : structuredClone(base); });
      state.texts[pane] = show(model.draft?.[p.slice]);
      refreshError();
      onChange();
    },
    format(pane) {
      try {
        state.texts[pane] = show(JSON.parse(state.texts[pane]));
      } catch (_) {
        // Invalid text stays as typed; its error is shown already.
      }
      return state.texts[pane];
    },
  };
}
