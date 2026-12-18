/* Discussion #681: when the Advanced Editor loads an activity that has at
   least one button map but lacks a map for a remote surface carried by other
   activities in the setup, it copies the activity's fullest existing map onto
   the missing surface, notifies the user once with human-readable remote
   names, clears the surface-missing block, and saves the new map cleanly.
   Activities with no maps at all stay untouched and still block. */
import { describe, it, beforeEach, afterEach } from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { checkGraph } from "../public/js/views/advanced-editor-rules.js";

const repoRoot = new URL("../../../", import.meta.url).pathname;

/* -- Minimal DOM + HTML parser so the real view module runs in Node -------- */

const decodeEntities = (s) => String(s ?? "")
  .replace(/&quot;/g, '"').replace(/&apos;/g, "'").replace(/&#39;/g, "'")
  .replace(/&lt;/g, "<").replace(/&gt;/g, ">").replace(/&amp;/g, "&");

const VOID_TAGS = new Set(["area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"]);

function selectorMatch(node, sel) {
  if (!node || node.nodeType !== 1) return false;
  const parts = sel.trim().split(/\s+/);
  if (parts.length > 1) {
    if (!selectorMatch(node, parts[parts.length - 1])) return false;
    let cur = node.parentNode;
    let pi = parts.length - 2;
    while (cur && pi >= 0) {
      if (selectorMatch(cur, parts[pi])) pi -= 1;
      cur = cur.parentNode;
    }
    return pi < 0;
  }
  let rest = parts[0];
  const tag = rest.match(/^([a-zA-Z0-9_-]+)/)?.[1];
  if (tag) {
    if (node.tagName !== tag.toUpperCase()) return false;
    rest = rest.slice(tag.length);
  }
  while (rest.length) {
    if (rest.startsWith("#")) {
      const m = rest.match(/^#([a-zA-Z0-9_-]+)/);
      if (!m || node.id !== m[1]) return false;
      rest = rest.slice(m[0].length);
    } else if (rest.startsWith(".")) {
      const m = rest.match(/^\.([a-zA-Z0-9_-]+)/);
      if (!m || !node.classList.contains(m[1])) return false;
      rest = rest.slice(m[0].length);
    } else if (rest.startsWith("[")) {
      const m = rest.match(/^\[([^=\]]+)(?:="([^"]*)")?\]/);
      if (!m) return false;
      const val = node.getAttribute(m[1]);
      if (m[2] !== undefined ? val !== m[2] : val === null) return false;
      rest = rest.slice(m[0].length);
    } else if (rest.startsWith(":disabled")) {
      if (!node.disabled) return false;
      rest = rest.slice(9);
    } else {
      return false;
    }
  }
  return true;
}

class DomClassList {
  constructor(el) { this.el = el; }
  _set() { return new Set(String(this.el.attributes.get("class") ?? "").split(/\s+/).filter(Boolean)); }
  _save(s) { this.el.setAttribute("class", [...s].join(" ")); }
  add(...names) { const s = this._set(); names.forEach((n) => s.add(n)); this._save(s); }
  remove(...names) { const s = this._set(); names.forEach((n) => s.delete(n)); this._save(s); }
  toggle(n, force) { const s = this._set(); const on = force ?? !s.has(n); if (on) s.add(n); else s.delete(n); this._save(s); return on; }
  contains(n) { return this._set().has(n); }
}

class DomElement {
  constructor(tagName, doc) {
    this.nodeType = 1;
    this.tagName = tagName.toUpperCase();
    this.ownerDocument = doc;
    this.attributes = new Map();
    this.children = [];
    this.parentNode = null;
    this.listeners = new Map();
    this.dataset = {};
    this.style = { setProperty() {} };
    this.classList = new DomClassList(this);
    this._text = "";
    this.value = "";
    this.checked = false;
    this.disabled = false;
    this.hidden = false;
    this.open = false;
  }
  get id() { return this.attributes.get("id") ?? ""; }
  set id(v) { this.setAttribute("id", String(v)); }
  get className() { return this.attributes.get("class") ?? ""; }
  set className(v) { this.setAttribute("class", String(v)); }
  setAttribute(k, v) {
    const val = v === undefined ? "" : String(v);
    this.attributes.set(k, val);
    if (k.startsWith("data-")) {
      const camel = k.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase());
      this.dataset[camel] = val;
    }
    if (k === "value") this.value = val;
    if (k === "checked") this.checked = true;
    if (k === "disabled") this.disabled = true;
    if (k === "hidden") this.hidden = true;
  }
  removeAttribute(k) {
    this.attributes.delete(k);
    if (k === "disabled") this.disabled = false;
    if (k === "hidden") this.hidden = false;
    if (k === "checked") this.checked = false;
  }
  getAttribute(k) { return this.attributes.has(k) ? this.attributes.get(k) : null; }
  hasAttribute(k) { return this.attributes.has(k); }
  appendChild(child) {
    if (child) {
      if (child.parentNode) child.remove();
      child.parentNode = this;
      this.children.push(child);
    }
    return child;
  }
  remove() {
    if (!this.parentNode) return;
    const i = this.parentNode.children.indexOf(this);
    if (i >= 0) this.parentNode.children.splice(i, 1);
    this.parentNode = null;
  }
  set textContent(v) { this.children = []; this._text = String(v ?? ""); }
  get textContent() { return this.children.length ? this.children.map((c) => c.textContent).join("") : this._text; }
  set innerHTML(html) {
    this.children = [];
    this._text = "";
    parseHtmlInto(this, String(html ?? ""));
  }
  get innerHTML() { return this.children.map((c) => c._serialize()).join("") || this._text; }
  _serialize() {
    if (this.nodeType === 3) return this._text;
    const attrs = [...this.attributes.entries()].map(([k, v]) => ` ${k}="${v}"`).join("");
    return `<${this.tagName.toLowerCase()}${attrs}>${this.innerHTML}</${this.tagName.toLowerCase()}>`;
  }
  addEventListener(ev, fn) {
    if (!this.listeners.has(ev)) this.listeners.set(ev, []);
    this.listeners.get(ev).push(fn);
  }
  removeEventListener(ev, fn) {
    const list = this.listeners.get(ev);
    if (list) this.listeners.set(ev, list.filter((f) => f !== fn));
  }
  dispatchEvent(event) {
    event.target ??= this;
    event.preventDefault ??= () => {};
    event.stopPropagation ??= () => { event._stopped = true; };
    let cur = this;
    while (cur) {
      event.currentTarget = cur;
      for (const fn of cur.listeners.get(event.type) ?? []) fn(event);
      if (event._stopped) break;
      cur = cur.parentNode;
    }
  }
  click() {
    if (this.disabled) return;
    this.dispatchEvent({ type: "click", target: this });
  }
  focus() { this.ownerDocument.activeElement = this; }
  closest(sel) {
    let cur = this;
    while (cur && cur.nodeType === 1) {
      if (sel.split(",").some((s) => selectorMatch(cur, s))) return cur;
      cur = cur.parentNode;
    }
    return null;
  }
  matches(sel) { return sel.split(",").some((s) => selectorMatch(this, s)); }
  querySelectorAll(sel) {
    const out = [];
    const sels = sel.split(",").map((s) => s.trim());
    const walk = (n) => {
      for (const c of n.children) {
        if (c.nodeType === 1) {
          if (sels.some((s) => selectorMatch(c, s))) out.push(c);
          walk(c);
        }
      }
    };
    walk(this);
    return out;
  }
  querySelector(sel) { return this.querySelectorAll(sel)[0] ?? null; }
  showModal() { this.open = true; }
  close() { this.open = false; this.dispatchEvent({ type: "close", target: this }); }
}

function parseHtmlInto(parent, html) {
  const stack = [parent];
  const tokenRe = /<!--[\s\S]*?-->|<(\/?)([a-zA-Z0-9_-]+)([^>]*)>|([^<]+)/g;
  let m;
  while ((m = tokenRe.exec(html))) {
    if (m[4] !== undefined) {
      const txt = decodeEntities(m[4]);
      if (txt) {
        stack[stack.length - 1].children.push({
          nodeType: 3, parentNode: stack[stack.length - 1], _text: txt,
          get textContent() { return this._text; }, _serialize() { return this._text; }, children: [],
        });
      }
      continue;
    }
    if (!m[2]) continue;
    const closing = m[1] === "/";
    const tag = m[2].toLowerCase();
    if (closing) {
      for (let i = stack.length - 1; i > 0; i--) {
        if (stack[i].tagName === tag.toUpperCase()) { stack.length = i; break; }
      }
      continue;
    }
    const el = new DomElement(tag, parent.ownerDocument);
    const attrRe = /([a-zA-Z0-9_:-]+)(?:=(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?/g;
    let am;
    const rawAttrs = m[3];
    while ((am = attrRe.exec(rawAttrs))) el.setAttribute(am[1], decodeEntities(am[2] ?? am[3] ?? am[4] ?? ""));
    stack[stack.length - 1].appendChild(el);
    if (!VOID_TAGS.has(tag) && !rawAttrs.trimEnd().endsWith("/")) stack.push(el);
  }
}

function installDom() {
  const doc = {
    activeElement: null,
    head: null,
    listeners: new Map(),
    createElement: (tag) => new DomElement(tag, doc),
    addEventListener(ev, fn) { if (!this.listeners.has(ev)) this.listeners.set(ev, []); this.listeners.get(ev).push(fn); },
    dispatchEvent(event) { for (const fn of this.listeners.get(event.type) ?? []) fn(event); },
    getElementById(id) { return this.body.querySelector(`#${id}`); },
    querySelector(s) { return this.body.querySelector(s); },
    querySelectorAll(s) { return this.body.querySelectorAll(s); },
  };
  doc.documentElement = new DomElement("html", doc);
  doc.head = new DomElement("head", doc);
  doc.body = new DomElement("body", doc);
  doc.documentElement.appendChild(doc.head);
  doc.documentElement.appendChild(doc.body);
  doc.body.innerHTML = `<div id="appBar"></div><div id="snackbars"></div><main id="main"></main>`;
  const notifications = [];
  const snackHost = doc.getElementById("snackbars");
  const desc = Object.getOwnPropertyDescriptor(DomElement.prototype, "innerHTML");
  Object.defineProperty(snackHost, "innerHTML", {
    get() { return desc.get.call(this); },
    set(v) {
      desc.set.call(this, v);
      const text = this.textContent.trim();
      if (text) notifications.push(text);
    },
  });
  const saved = {
    document: globalThis.document, window: globalThis.window, location: globalThis.location,
    fetch: globalThis.fetch, CustomEvent: globalThis.CustomEvent, localStorage: globalThis.localStorage,
    matchMedia: globalThis.matchMedia,
  };
  globalThis.document = doc;
  globalThis.CustomEvent = class CustomEvent { constructor(t, o = {}) { this.type = t; this.detail = o.detail; } };
  globalThis.localStorage = { getItem: () => null, setItem() {} };
  globalThis.matchMedia = () => ({ matches: false });
  globalThis.location = { hash: "#editor" };
  globalThis.window = { location: globalThis.location, addEventListener() {}, removeEventListener() {}, scrollTo() {} };
  return {
    doc,
    notifications,
    restore() {
      for (const [k, v] of Object.entries(saved)) {
        if (v === undefined) delete globalThis[k];
        else globalThis[k] = v;
      }
    },
  };
}

/* -- Fixtures & fetch stub ------------------------------------------------- */

const cmd = (dev, name, eventType = 1) => ({
  __type: "ButtonCommandAction", "DeviceId-": dev, CommandName: name,
  "FunctionId-": 0, Order: 0, EventType: eventType, Id: 0,
});
const seqAction = (seqId, eventType = 1) => ({
  __type: "ButtonSequenceAction", SequenceId: seqId, Order: 0, EventType: eventType, Id: 0,
});
const hard = (id, key, action = cmd(10, key)) => ({
  __type: "HardRemoteButton", ButtonId: id, ButtonKey: key, ButtonState: 1,
  FunctionGroupType: 0, ButtonAction: action, ButtonLongPressAction: null, ButtonDoublePressAction: null,
});
const soft = (id, label, index, activityId, action = cmd(10, label)) => ({
  __type: "SoftRemoteButton", ButtonId: id, TextOnRemote: label, ButtonState: 1,
  FunctionGroupType: 0, MenuItem: { MenuName: `Activity.${activityId}`, IndexInMenu: index },
  ButtonAction: action, ButtonLongPressAction: null, ButtonDoublePressAction: null,
});

const SURFACES = {
  16414: { "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001 },
  16417: { "RemoteId-": 8002, "SurfaceId-": 7101, "ButtonMapSurfaceId-": 7101 },
  16422: { "RemoteId-": 8003, "SurfaceId-": 7201, "ButtonMapSurfaceId-": 7201 },
};

const amap = (activity, mapId, buttons, prefix = "16414", extra = {}) => ({
  __type: "ActivityButtonMap", "ButtonMapId-": mapId, "ActivityId-": activity,
  ButtonMapIdentifier: `${prefix}Activity${activity}`, ...SURFACES[prefix],
  DateModified: "/Date(1700000000000+0000)/", Sequences: [], Buttons: buttons, ...extra,
});
const role = (dev, type = "DisplayActivityRole", id = 9000 + dev, order = 1) => ({
  __type: type, "DeviceId-": dev, "Id-": id, PowerOnOrder: order, PowerOffOrder: order,
  SelectedInput: null, NextDevicePowerOnDelay: null,
});
const fnMap = (activity) => ({
  __type: "ActivityFunctionMap", "ActivityId-": activity,
  UIModeName: `Functions.UserConfigurator.${activity}`, FunctionGroups: [],
});

function baseConfig() {
  return {
    revision: "rev1",
    activityList: {
      Activities: [
        { "Id-": 301, Name: "Watch TV", ActivityDisplayName: "Watch TV", ActivityOrder: 0, Type: 1, ActivityGroup: 1, Roles: [role(10), role(11, "VolumeActivityRole", 9011, 2)], EnterActions: [], LeaveActions: [] },
        { "Id-": 302, Name: "Music", ActivityDisplayName: "Music", ActivityOrder: 1, Type: 4, ActivityGroup: 3, Roles: [role(11, "VolumeActivityRole", 9111, 1)], EnterActions: [], LeaveActions: [] },
      ],
    },
    mapList: {
      ButtonMaps: [
        // Activity 301 has ONLY a 16417 (Touch screen) map, missing 16414 (Smart Control).
        amap(301, 5311, [
          hard(2011, "VolumeUp", cmd(11, "VolumeUp")),
          hard(2012, "Menu", seqAction(77)),
          soft(2013, "Info", 0, 301, cmd(10, "Info", 0)),
        ], "16417", {
          Sequences: [{ SequenceId: 77, Name: "Open Guide", Actions: [cmd(10, "Menu"), { __type: "ButtonDelayAction", Duration: 500, Order: 1 }] }],
        }),
        // Activity 302 carries both 16414 and 16417 maps.
        amap(302, 5302, [hard(2101, "VolumeUp", cmd(11, "VolumeUp"))], "16414"),
        amap(302, 5312, [hard(2111, "VolumeUp", cmd(11, "VolumeUp"))], "16417"),
      ],
    },
    functionList: { FunctionMaps: [fnMap(301), fnMap(302)] },
    deviceList: {
      DevicesWithFeatures: [
        { Device: { "Id-": 10, Name: "LG TV", Transport: 1 }, Commands: [{ Name: "Menu" }, { Name: "Info" }] },
        { Device: { "Id-": 11, Name: "Amp", Transport: 1 }, Commands: [{ Name: "VolumeUp" }] },
      ],
    },
  };
}

function wireFetch(start) {
  let server = structuredClone(start);
  const saves = [];
  globalThis.fetch = async (url, init = {}) => {
    const u = new URL(String(url), "http://hub.local");
    const reply = (status, body) => ({ ok: status >= 200 && status < 300, status, text: async () => JSON.stringify(body), json: async () => body });
    if (u.pathname === "/api/activity-config") return reply(200, { ...server, ok: true });
    if (u.pathname === "/api/activity-save") {
      const body = JSON.parse(init.body);
      saves.push(body);
      server = { ...server, activityList: body.activityList ?? server.activityList, mapList: body.mapList ?? server.mapList, functionList: body.functionList ?? server.functionList, revision: `rev${saves.length + 1}` };
      return reply(200, { ok: true, revision: server.revision });
    }
    return reply(404, { ok: false });
  };
  return { server: () => server, saves };
}

function luaValidates(graph) {
  const dir = mkdtempSync(path.join(tmpdir(), "automap-"));
  try {
    const file = path.join(dir, "cases.json");
    writeFileSync(file, JSON.stringify({ cases: [{ name: "auto-mapped save", expect: "valid", graph }] }));
    return execFileSync("luajit", ["tools/touch-validator/codexactivity-validate-test.lua", file], { cwd: repoRoot, encoding: "utf8" });
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

const settle = (ms = 40) => new Promise((r) => setTimeout(r, ms));

describe("discussion #681: Advanced Editor auto-maps missing remote surfaces on load", () => {
  let env;

  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  async function mount(seed, args = []) {
    const hub = await import("../public/js/state.js");
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const wire = wireFetch(seed);
    hub.state.config = null;
    hub.state.configLoaded = false;
    hub.state.configError = null;
    hub.state.currentId = "-1";
    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    const view = createAdvancedEditorView(section);
    await view.onShow({ args });
    return { view, section, wire, hub };
  }

  it("auto-creates a missing remote map from the activity's existing map, clears surface-missing, notifies once, and saves cleanly", async (t) => {
    const seed = baseConfig();
    const existingMapIds = new Set(seed.mapList.ButtonMaps.map((m) => m["ButtonMapId-"]));
    const existingButtonIds = new Set(seed.mapList.ButtonMaps.flatMap((m) => m.Buttons).map((b) => b.ButtonId));

    const { section, wire } = await mount(seed, ["301"]);

    // No surface-missing blocking error remains.
    const issues = section.querySelectorAll(".ae-issue").map((el) => el.textContent.trim());
    assert.equal(issues.some((msg) => /no map for remote/i.test(msg)), false, `unexpected surface-missing issue: ${issues.join("; ")}`);

    // One notification naming activity and human-readable remote names (not raw 16414 alone).
    assert.equal(env.notifications.length, 1, `expected 1 notification, got ${JSON.stringify(env.notifications)}`);
    assert.match(env.notifications[0], /Watch TV/);
    assert.match(env.notifications[0], /Smart Control/);
    assert.match(env.notifications[0], /Touch screen/);
    assert.doesNotMatch(env.notifications[0], /\b16414\b/);

    // Normal Save succeeds and sends the auto-created map in the payload.
    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.equal(wire.saves.length, 1, "Save should post without blocking");
    const saved = wire.saves[0];
    const created = saved.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16414Activity301");
    assert.ok(created, "saved payload contains 16414Activity301");
    assert.equal(created["ActivityId-"], 301);
    assert.equal(created.__type, "ActivityButtonMap");
    assert.equal(created["RemoteId-"], SURFACES[16414]["RemoteId-"]);
    assert.equal(created["SurfaceId-"], SURFACES[16414]["SurfaceId-"]);
    assert.equal(created["ButtonMapSurfaceId-"], SURFACES[16414]["ButtonMapSurfaceId-"]);
    assert.ok(Number.isSafeInteger(created["ButtonMapId-"]) && created["ButtonMapId-"] > 0 && !existingMapIds.has(created["ButtonMapId-"]), "fresh map id");
    assert.equal(created.Buttons.length, 3, "copied all buttons from donor map");
    assert.deepEqual(created.Buttons.map((b) => b.ButtonKey || b.TextOnRemote), ["VolumeUp", "Menu", "Info"]);
    assert.ok(created.Buttons.every((b) => Number.isSafeInteger(b.ButtonId) && b.ButtonId > 0 && !existingButtonIds.has(b.ButtonId)), "fresh button ids");
    assert.equal(new Set(created.Buttons.map((b) => b.ButtonId)).size, 3, "distinct button ids");
    assert.equal(created.Sequences.length, 1, "copied sequences from donor map");
    assert.equal(created.Sequences[0].SequenceId, 77);

    const graph = { activityList: wire.server().activityList, mapList: saved.mapList, functionList: wire.server().functionList, deviceList: seed.deviceList };
    assert.deepEqual(checkGraph(graph, { activityId: "301" }).filter((i) => i.blocks), []);
    if (spawnSync("luajit", ["-v"]).status !== 0) return t.skip("luajit is not available");
    assert.match(luaValidates(graph), /PASS auto-mapped save/);
  });

  it("copies from the activity's fullest existing map (most buttons) when multiple donor maps exist", async () => {
    const seed = baseConfig();
    // Add a sparse Companion (16422) map with 1 button to activity 301 BEFORE the 3-button Touch map,
    // and add 16422 to activity 302 so only 16414 is missing on 301.
    seed.mapList.ButtonMaps.unshift(amap(301, 5321, [hard(2021, "VolumeUp", cmd(11, "VolumeUp"))], "16422"));
    seed.mapList.ButtonMaps.push(amap(302, 5322, [hard(2121, "VolumeUp", cmd(11, "VolumeUp"))], "16422"));

    const { section, wire } = await mount(seed, ["301"]);

    assert.equal(env.notifications.length, 1);
    assert.match(env.notifications[0], /Smart Control/);
    assert.match(env.notifications[0], /Touch screen/, "notification names the fullest donor map");

    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.equal(wire.saves.length, 1);
    const created = wire.saves[0].mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16414Activity301");
    assert.ok(created);
    assert.equal(created.Buttons.length, 3, "copied the 3-button Touch map, not the 1-button Companion map");
    assert.equal(created.Sequences.length, 1);
  });

  it("leaves an activity with no maps at all untouched, produces no notification, and keeps surface-missing blocking", async () => {
    const seed = baseConfig();
    seed.activityList.Activities.push({
      "Id-": 303, Name: "Empty Activity", ActivityDisplayName: "Empty Activity",
      ActivityOrder: 2, Type: 1, ActivityGroup: 1, Roles: [role(10)], EnterActions: [], LeaveActions: [],
    });
    seed.functionList.FunctionMaps.push(fnMap(303));

    const { section, wire } = await mount(seed, ["303"]);

    assert.deepEqual(env.notifications, [], "no notification for an activity with no maps");
    assert.equal(section.dataset.dirty, "false", "activity with no maps stays untouched");
    const issues = section.querySelectorAll(".ae-issue").map((el) => el.textContent.trim());
    assert.ok(issues.some((msg) => /no map for remote/i.test(msg)), `surface-missing still fires: ${JSON.stringify(issues)}`);

    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.equal(wire.saves.length, 0, "Save stays blocked when no donor map exists");
  });

  it("produces no notification and no change when an activity already has maps for every remote in the setup", async () => {
    const seed = baseConfig();
    const { section } = await mount(seed, ["302"]);

    assert.equal(section.querySelector("[data-title]")?.textContent, "Music");
    assert.deepEqual(env.notifications, [], "no notification when every remote is already mapped");
    assert.equal(section.dataset.dirty, "false", "no unsaved changes when every remote is already mapped");
    assert.deepEqual(section.querySelectorAll(".ae-issue").map((el) => el.textContent.trim()), []);
  });

  it("shows one notification when multiple missing surfaces are auto-mapped on the same load", async () => {
    const seed = baseConfig();
    seed.mapList.ButtonMaps.push(amap(302, 5322, [hard(2121, "VolumeUp", cmd(11, "VolumeUp"))], "16422"));

    const { section, wire } = await mount(seed, ["301"]);

    assert.equal(env.notifications.length, 1, "still only one notification for multiple missing remotes");
    assert.match(env.notifications[0], /Smart Control/);
    assert.match(env.notifications[0], /Companion/);
    assert.match(env.notifications[0], /Watch TV/);

    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.equal(wire.saves.length, 1);
    assert.ok(wire.saves[0].mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16414Activity301"));
    assert.ok(wire.saves[0].mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16422Activity301"));
  });

  it("does not treat a 16420 keyboard HID map as a remote donor map", async () => {
    const seed = baseConfig();
    seed.activityList.Activities.push({
      "Id-": 304, Name: "Keyboard Only", ActivityDisplayName: "Keyboard Only",
      ActivityOrder: 2, Type: 1, ActivityGroup: 1, Roles: [role(10)], EnterActions: [], LeaveActions: [],
    });
    seed.mapList.ButtonMaps.push({
      __type: "ActivityButtonMap", "ButtonMapId-": 5340, "ActivityId-": 304,
      ButtonMapIdentifier: "16420Activity304", "RemoteId-": 8009, "SurfaceId-": 7901, "ButtonMapSurfaceId-": 7901,
      Sequences: [], Buttons: [hard(2401, "Menu", cmd(10, "Menu"))],
    });
    seed.functionList.FunctionMaps.push(fnMap(304));

    const { section } = await mount(seed, ["304"]);
    assert.deepEqual(env.notifications, []);
    assert.equal(section.dataset.dirty, "false");
    assert.ok(section.querySelectorAll(".ae-issue").some((el) => /no map for remote/i.test(el.textContent)));
  });

  it("auto-maps on bare #editor load (openFirst) and does not re-map after save", async () => {
    const seed = baseConfig();
    const { view, section, wire } = await mount(seed);

    assert.equal(section.querySelector("[data-title]")?.textContent, "Watch TV");
    assert.equal(env.notifications.length, 1);
    assert.match(env.notifications[0], /Smart Control/);

    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.equal(wire.saves.length, 1);
    assert.equal(section.dataset.dirty, "false");

    // Switching away and back after save produces no auto-map notification.
    env.notifications.length = 0;
    section.querySelector('[data-select="302"]').click();
    await settle();
    section.querySelector('[data-select="301"]').click();
    await settle();
    assert.deepEqual(env.notifications, []);
    assert.equal(section.dataset.dirty, "false");
    view.onHide();
  });

  it("auto-maps and validates the real #201 Logitech export fixture against Lua validateGraph", async (t) => {
    const fixture = {
      revision: "rev1",
      ...JSON.parse(readFileSync(new URL("../fixtures/issue201/activity-config.json", import.meta.url), "utf8")),
    };
    const activityId = "52529231";
    const donor = fixture.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${activityId}`);
    assert.ok(donor && donor.Buttons.length > 0);
    assert.equal(fixture.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${activityId}`), undefined);

    const { section, wire } = await mount(fixture, [activityId]);

    assert.equal(env.notifications.length, 1);
    assert.match(env.notifications[0], /Smart Control/);
    assert.match(env.notifications[0], /Touch screen/);

    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.equal(wire.saves.length, 1, "saved real fixture cleanly without Fix and save");
    const saved = wire.saves[0];
    const created = saved.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${activityId}`);
    assert.ok(created);
    assert.equal(created.Buttons.length, donor.Buttons.length);
    assert.equal(created.Sequences.length, donor.Sequences.length);

    const graph = { activityList: wire.server().activityList, mapList: saved.mapList, functionList: wire.server().functionList, deviceList: fixture.deviceList };
    assert.deepEqual(checkGraph(graph, { activityId }).filter((i) => i.blocks), []);
    if (spawnSync("luajit", ["-v"]).status !== 0) return t.skip("luajit is not available");
    assert.match(luaValidates(graph), /PASS auto-mapped save/);
  });
});
