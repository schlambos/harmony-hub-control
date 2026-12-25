import { describe, it, beforeEach, afterEach } from "node:test";
import assert from "node:assert/strict";

/* The real remote view on a small DOM, with a controllable clock. */
const decodeEntities = (s) => String(s ?? "")
  .replace(/&quot;/g, '"').replace(/&apos;/g, "'").replace(/&#39;/g, "'")
  .replace(/&lt;/g, "<").replace(/&gt;/g, ">").replace(/&amp;/g, "&");
const VOID_TAGS = new Set(["area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"]);

function selectorMatch(node, sel) {
  if (!node || node.nodeType !== 1) return false;
  const parts = sel.trim().split(/\s+/);
  if (parts.length > 1) {
    if (!selectorMatch(node, parts.at(-1))) return false;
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
    } else if (rest.startsWith(":not(:disabled)")) {
      if (node.disabled) return false;
      rest = rest.slice(15);
    } else if (rest.startsWith(":last-of-type")) {
      const siblings = (node.parentNode?.children ?? []).filter((c) => c.tagName === node.tagName);
      if (siblings.at(-1) !== node) return false;
      rest = rest.slice(13);
    } else return false;
  }
  return true;
}

class DomClassList {
  constructor(el) { this.el = el; }
  _set() { return new Set(String(this.el.attributes.get("class") ?? "").split(/\s+/).filter(Boolean)); }
  _save(s) { this.el.setAttribute("class", [...s].join(" ")); }
  add(...n) { const s = this._set(); for (const x of n) for (const p of String(x).split(/\s+/)) if (p) s.add(p); this._save(s); }
  remove(...n) { const s = this._set(); for (const x of n) for (const p of String(x).split(/\s+/)) s.delete(p); this._save(s); }
  toggle(x, force) { const s = this._set(); const on = force !== undefined ? Boolean(force) : !s.has(x); if (on) s.add(x); else s.delete(x); this._save(s); return on; }
  contains(x) { return this._set().has(x); }
  toString() { return this.el.attributes.get("class") ?? ""; }
}

class DomElement {
  constructor(tag, doc) {
    this.nodeType = 1;
    this.ownerDocument = doc;
    this.tagName = String(tag).toUpperCase();
    this.children = [];
    this.attributes = new Map();
    this.dataset = {};
    this.listeners = new Map();
    this.classList = new DomClassList(this);
    this.style = {};
    this.parentNode = null;
    this.hidden = false;
    this.open = false;
    this.disabled = false;
    this.checked = false;
    this._value = undefined;
    this._text = "";
    this.scrollTop = 0;
    this.scrollLeft = 0;
    this.clientHeight = 400;
    this.clientWidth = 400;
    this.offsetLeft = 0;
    this.offsetTop = 0;
    this.offsetHeight = 40;
    this.offsetWidth = 80;
  }
  get id() { return this.attributes.get("id") ?? ""; }
  set id(v) { this.setAttribute("id", v); }
  get className() { return this.attributes.get("class") ?? ""; }
  set className(v) { this.setAttribute("class", v); }
  get value() {
    if (this._value !== undefined) return this._value;
    if (this.tagName === "SELECT") {
      const opt = this.querySelectorAll("option").find((o) => o.attributes.has("selected")) ?? this.querySelector("option");
      return opt ? (opt.getAttribute("value") ?? opt.textContent) : "";
    }
    return this.getAttribute("value") ?? "";
  }
  set value(v) { this._value = String(v ?? ""); this.setAttribute("value", this._value); }
  setAttribute(k, v) {
    const val = String(v);
    this.attributes.set(k, val);
    if (k.startsWith("data-")) {
      const key = k.slice(5).replace(/-([a-z])/g, (_, ch) => ch.toUpperCase());
      this.dataset[key] = val;
    }
    if (k === "disabled") this.disabled = true;
    if (k === "checked") this.checked = true;
    if (k === "hidden") this.hidden = true;
  }
  getAttribute(k) { return this.attributes.get(k) ?? null; }
  hasAttribute(k) { return this.attributes.has(k); }
  removeAttribute(k) {
    this.attributes.delete(k);
    if (k === "disabled") this.disabled = false;
    if (k === "checked") this.checked = false;
    if (k === "hidden") this.hidden = false;
  }
  get isConnected() {
    let cur = this;
    while (cur.parentNode) cur = cur.parentNode;
    return cur === this.ownerDocument?.documentElement || cur === this.ownerDocument?.body;
  }
  appendChild(child) {
    if (child && typeof child === "object") {
      child.parentNode = this;
      this.children.push(child);
    }
    return child;
  }
  append(...nodes) { for (const n of nodes) if (n) this.appendChild(n); }
  replaceChildren(...nodes) { this.children = []; this._text = ""; for (const n of nodes) this.appendChild(n); }
  remove() {
    if (!this.parentNode) return;
    const i = this.parentNode.children.indexOf(this);
    if (i >= 0) this.parentNode.children.splice(i, 1);
    this.parentNode = null;
  }
  set textContent(v) { this.children = []; this._text = String(v ?? ""); }
  get textContent() { return this.children.length ? this.children.map((c) => c.textContent).join("") : this._text; }
  set innerHTML(html) { this.children = []; this._text = ""; parseHtmlInto(this, String(html ?? "")); }
  get innerHTML() { return this.children.map((c) => c._serialize()).join("") || this._text; }
  _serialize() {
    if (this.nodeType === 3) return this._text;
    const attrs = [...this.attributes.entries()].map(([k, v]) => ` ${k}="${v}"`).join("");
    return `<${this.tagName.toLowerCase()}${attrs}>${this.innerHTML}</${this.tagName.toLowerCase()}>`;
  }
  addEventListener(ev, fn) { if (!this.listeners.has(ev)) this.listeners.set(ev, []); this.listeners.get(ev).push(fn); }
  removeEventListener(ev, fn) { const list = this.listeners.get(ev); if (list) this.listeners.set(ev, list.filter((f) => f !== fn)); }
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
  click() { if (!this.disabled) this.dispatchEvent({ type: "click", target: this, detail: 0 }); }
  changeValue(val) { this.value = val; this.dispatchEvent({ type: "change", target: this }); }
  inputValue(val) { this.value = val; this.dispatchEvent({ type: "input", target: this }); }
  showModal() { this.open = true; }
  scrollIntoView() {}
  close() { this.open = false; for (const fn of this.listeners.get("close") ?? []) fn({ type: "close", target: this }); }
  focus() { this.ownerDocument.activeElement = this; }
  closest(sel) { let cur = this; while (cur && cur.nodeType === 1) { if (sel.split(",").some((s) => selectorMatch(cur, s))) return cur; cur = cur.parentNode; } return null; }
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
  contains(node) { let cur = node; while (cur) { if (cur === this) return true; cur = cur.parentNode; } return false; }
  getBoundingClientRect() { return { left: 0, right: this.offsetWidth, top: 0, bottom: this.offsetHeight }; }
  setPointerCapture() {}
}

function parseHtmlInto(parent, html) {
  const stack = [parent];
  const tokenRe = /<!--[\s\S]*?-->|<(\/?)([a-zA-Z0-9_-]+)([^>]*)>|([^<]+)/g;
  let m;
  while ((m = tokenRe.exec(html))) {
    if (m[4] !== undefined) {
      const txt = decodeEntities(m[4]);
      if (txt) stack.at(-1).children.push({ nodeType: 3, parentNode: stack.at(-1), _text: txt, get textContent() { return this._text; }, _serialize() { return this._text; }, children: [] });
      continue;
    }
    if (!m[2]) continue;
    const closing = m[1] === "/";
    const tag = m[2].toLowerCase();
    if (closing) {
      for (let i = stack.length - 1; i > 0; i--) if (stack[i].tagName === tag.toUpperCase()) { stack.length = i; break; }
      continue;
    }
    const el = new DomElement(tag, parent.ownerDocument);
    const attrRe = /([a-zA-Z0-9_:-]+)(?:=(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?/g;
    let am;
    while ((am = attrRe.exec(m[3]))) el.setAttribute(am[1], decodeEntities(am[2] ?? am[3] ?? am[4] ?? ""));
    stack.at(-1).appendChild(el);
    if (!VOID_TAGS.has(tag) && !m[3].trimEnd().endsWith("/")) stack.push(el);
  }
}

function fakeClock() {
  let now = 0;
  let nextId = 1;
  const jobs = new Map();
  const flush = async () => { for (let i = 0; i < 60; i++) await Promise.resolve(); };
  const setTimeout = (fn, ms = 0) => { const id = nextId++; jobs.set(id, { fn, at: now + Number(ms || 0), every: 0 }); return id; };
  const setInterval = (fn, ms = 0) => { const id = nextId++; jobs.set(id, { fn, at: now + Number(ms || 0), every: Number(ms || 0) }); return id; };
  const clear = (id) => jobs.delete(id);
  return {
    now: () => now,
    setTimeout, setInterval, clearTimeout: clear, clearInterval: clear,
    flush,
    async advance(ms) {
      const end = now + ms;
      await flush();
      for (;;) {
        let next = null;
        for (const [id, job] of jobs) if (job.at <= end && (!next || job.at < next[1].at || (job.at === next[1].at && id < next[0]))) next = [id, job];
        if (!next) break;
        const [id, job] = next;
        now = job.at;
        if (job.every) job.at += job.every; else jobs.delete(id);
        job.fn();
        await flush();
      }
      now = end;
      await flush();
    },
  };
}

function installDom() {
  const names = ["document", "window", "location", "history", "CSS", "fetch", "CustomEvent", "localStorage", "matchMedia", "setTimeout", "setInterval", "clearTimeout", "clearInterval"];
  const saved = Object.fromEntries(names.map((k) => [k, globalThis[k]]));
  const clock = fakeClock();
  const doc = {
    activeElement: null,
    hidden: false,
    listeners: new Map(),
    createElement: (tag) => new DomElement(tag, doc),
    addEventListener(ev, fn) { if (!this.listeners.has(ev)) this.listeners.set(ev, []); this.listeners.get(ev).push(fn); },
    removeEventListener() {},
    dispatchEvent(event) { for (const fn of this.listeners.get(event.type) ?? []) fn(event); },
    getElementById(id) { return this.body.querySelector(`#${id}`); },
    querySelector(s) { return this.body.querySelector(s); },
    querySelectorAll(s) { return this.body.querySelectorAll(s); },
  };
  doc.documentElement = new DomElement("html", doc);
  doc.body = new DomElement("body", doc);
  doc.documentElement.appendChild(doc.body);
  doc.body.innerHTML = `<div id="appbar"><button id="appbarBack"></button><span id="appbarTitle"></span><div id="appbarActions"></div></div><div id="app"></div><div id="snackbars"></div><main id="main"></main>`;
  globalThis.document = doc;
  globalThis.CSS = { escape: (s) => String(s).replace(/["\\]/g, "\\$&") };
  globalThis.CustomEvent = class CustomEvent { constructor(t, o = {}) { this.type = t; this.detail = o.detail; } };
  globalThis.localStorage = { getItem: () => null, setItem() {} };
  globalThis.matchMedia = () => ({ matches: false });
  globalThis.location = { hash: "#remote/100" };
  globalThis.history = { state: null, replaceState() {} };
  globalThis.window = { location: globalThis.location, addEventListener() {}, removeEventListener() {}, scrollTo() {}, innerHeight: 800 };
  globalThis.setTimeout = clock.setTimeout;
  globalThis.setInterval = clock.setInterval;
  globalThis.clearTimeout = clock.clearTimeout;
  globalThis.clearInterval = clock.clearInterval;
  return {
    doc, clock,
    restore() {
      for (const [k, v] of Object.entries(saved)) if (v === undefined) delete globalThis[k]; else globalThis[k] = v;
      for (const k of ["setTimeout", "setInterval", "clearTimeout", "clearInterval"]) if (saved[k] === undefined) delete globalThis[k]; else globalThis[k] = saved[k];
    },
  };
}

const command = (deviceId, name, order, duration = null, transport = 1) => ({
  __type: "ButtonCommandAction", "DeviceId-": deviceId, CommandName: name, "FunctionId-": 0,
  Order: order, EventType: 0, Id: 0, Duration: duration, TransportType: transport,
});
const delay = (seconds, order) => ({ __type: "ButtonDelayAction", Duration: seconds, Order: order });
const sequence = (id, name, actions) => ({ SequenceId: id, Name: name, Actions: actions });

function makeConfig({ sequences, yellow = "501", soft = "501" } = {}) {
  const seq = sequences ?? [sequence(501, "Long three", [command(10, "3", 1, 1500)]), sequence(502, "Other", [command(10, "4", 1)])];
  const hard = (key, id, buttonId) => ({
    __type: "HardRemoteButton", ButtonId: buttonId, ButtonKey: key, ButtonState: 1, FunctionGroupType: 0,
    ButtonAction: id == null ? null : { __type: "ButtonSequenceAction", SequenceId: Number(id), Order: 0, EventType: 1, Id: 0 },
    ButtonLongPressAction: null, ButtonDoublePressAction: null,
  });
  const volume = {
    __type: "HardRemoteButton", ButtonId: 2002, ButtonKey: "VolumeUp", ButtonState: 1, FunctionGroupType: 0,
    ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "VolumeUp", "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 },
    ButtonLongPressAction: null, ButtonDoublePressAction: null,
  };
  const softButton = {
    __type: "SoftRemoteButton", ButtonId: 2011, FunctionGroupType: 0, ButtonState: 1, TextOnRemote: "Custom", MenuItem: { IndexInMenu: 0, MenuName: "Activity.100" },
    ButtonAction: { __type: "ButtonSequenceAction", SequenceId: Number(soft), Order: 0, EventType: 0, Id: 0 }, ButtonLongPressAction: null, ButtonDoublePressAction: null,
  };
  const map = (identifier, id, buttons) => ({
    __type: "ActivityButtonMap", "ButtonMapId-": id, "ActivityId-": 100, ButtonMapIdentifier: identifier,
    "RemoteId-": 8001, "SurfaceId-": id + 100, "ButtonMapSurfaceId-": id + 100, Sequences: structuredClone(seq), Buttons: buttons,
  });
  const devices = [
    { id: 10, name: "LG TV", transport: 1, names: ["3", "4", "5", "6", "VolumeUp"] },
    { id: 20, name: "Bluetooth TV", transport: 32, names: ["3", "4", "5", "6", "VolumeUp"] },
    { id: 11, name: "Network TV", transport: 64, names: ["Net"] },
  ].map((d) => ({
    Device: { "Id-": d.id, Name: d.name, Transport: d.transport },
    Commands: d.names.map((name, i) => ({ Name: name, "FunctionId-": i, TransportType: d.transport })),
    DeviceFeatures: [],
  }));
  return {
    ok: true, revision: "rev1",
    activityList: { Activities: [{ "Id-": 100, Name: "Watch TV", ActivityDisplayName: "Watch TV", ActivityOrder: 0, Type: 1, ActivityGroup: 1, IsTuningDefault: true, EnterActions: [], LeaveActions: [], Roles: [{ __type: "DisplayActivityRole", "DeviceId-": 10, "Id-": 9001, PowerOnOrder: 0, PowerOffOrder: 0, SelectedInput: null, NextDevicePowerOnDelay: null }] }] },
    mapList: { ButtonMaps: [
      map("16414Activity100", 5001, [hard("Yellow", yellow, 2001), volume]),
      map("16417Activity100", 5002, [softButton, hard("Yellow", yellow, 2012)]),
    ] },
    functionList: { FunctionMaps: [{ __type: "ActivityFunctionMap", "ActivityId-": 100, UIModeName: "Functions.UserConfigurator.100", FunctionGroups: [] }] },
    deviceList: { DevicesWithFeatures: devices },
  };
}

function response(status, body) {
  return { ok: status >= 200 && status < 300, status, text: async () => JSON.stringify(body), json: async () => body };
}

let env;

beforeEach(() => { env = installDom(); });
afterEach(() => env?.restore());

describe("issue #785 hard-key sequence selection", () => {
  it("marks only the assigned sequence and keeps the on-screen picker control", async () => {
    const config = makeConfig();
    config.mapList.ButtonMaps = config.mapList.ButtonMaps.filter((m) => m.ButtonMapIdentifier.startsWith("16417"));
    const server = structuredClone(config);
    globalThis.fetch = async (path) => {
      if (String(path) === "/api/activity-config") return response(200, { ...server, ok: true });
      if (String(path) === "/api/remotes") return response(200, { ok: true, remotes: [] });
      return response(404, { ok: false });
    };
    const hub = await import("../public/js/state.js");
    const { createTouchScreenView } = await import("../public/js/views/touch-screen.js");
    hub.state.config = structuredClone(server);
    hub.state.configLoaded = true;
    hub.state.configError = null;
    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    await createTouchScreenView(section).onShow({ args: ["100"] });
    await env.clock.flush();

    section.querySelector('[data-tab="hard"]').click();
    section.querySelector('[data-hedit="Yellow"]').click();
    const sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    const rows = sheet.querySelectorAll("[data-h-seq]");
    assert.equal(rows.length, 2);
    const marked = rows.filter((row) => row.querySelector("svg.pick-check"));
    assert.deepEqual(marked.map((row) => row.dataset.hSeq), ["501"]);
    assert.equal(rows.find((row) => row.dataset.hSeq === "502").querySelector("svg.pick-check"), null);

    section.querySelector('[data-tab="soft"]').click();
    section.querySelector("[data-edit]").click();
    const control = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    const picks = control.querySelectorAll("[data-pick-seq]");
    const controlMarked = picks.filter((row) => row.querySelector("svg.pick-check"));
    assert.deepEqual(controlMarked.map((row) => row.dataset.pickSeq), ["501"]);
  });
});
