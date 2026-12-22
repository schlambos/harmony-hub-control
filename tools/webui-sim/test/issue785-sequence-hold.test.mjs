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

/* Unique across clocks: the snackbar clears its last timer in a later test. */
let nextId = 1;

function fakeClock() {
  let now = 0;
  const jobs = new Map();
  const flush = async () => { for (let i = 0; i < 60; i++) await Promise.resolve(); };
  const setTimeout = (fn, ms = 0) => { const id = nextId++; jobs.set(id, { fn, at: now + Number(ms || 0), every: 0 }); return id; };
  const setInterval = (fn, ms = 0) => { const id = nextId++; jobs.set(id, { fn, at: now + Number(ms || 0), every: Number(ms || 0) }); return id; };
  const clear = (id) => jobs.delete(id);
  return {
    now: () => now,
    pending: () => jobs.size,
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
  doc.body.innerHTML = `<div id="appbar"></div><div id="app"></div><div id="snackbars"></div><main id="main"></main>`;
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

/* A hub answer that takes `ms` on the test's clock. */
const later = (ms, reply = null) => new Promise((resolve) => setTimeout(() => resolve(reply), ms));

let env;
let hub;
let createRemoteView;
let clearSendLog;
let sendLogEntries;
let calls;
let failPress = false;
let answer = null; // (call) => its response, or a promise of one; null for the usual one

beforeEach(async () => {
  env = installDom();
  calls = [];
  failPress = false;
  answer = null;
  globalThis.fetch = async (path, options = {}) => {
    if (String(path) === "/api/ir-send") {
      const form = new URLSearchParams(options.body);
      const call = { ...Object.fromEntries(form), at: env.clock.now() };
      calls.push(call);
      if (answer) {
        const reply = await answer(call);
        call.answeredAt = env.clock.now();
        if (reply) return reply;
      }
      if (failPress && call.status === "press" && call.command === "3") return response(502, { ok: false, error: "press failed" });
      return response(200, { ok: true, sent: true });
    }
    return response(404, { ok: false });
  };
  hub = await import("../public/js/state.js");
  ({ createRemoteView } = await import("../public/js/views/remote.js"));
  ({ clearSendLog, sendLogEntries } = await import("../public/js/views/remote-pad.js"));
  clearSendLog();
});

afterEach(() => env?.restore());

async function openRemote(config) {
  hub.state.config = structuredClone(config);
  hub.state.configLoaded = true;
  hub.state.configError = null;
  hub.state.currentId = "100";
  hub.state.pendingId = "";
  hub.state.stateError = null;
  hub.state.runError = null;
  const section = env.doc.createElement("section");
  env.doc.body.querySelector("#main").appendChild(section);
  createRemoteView(section).onShow({ args: ["100"] });
  await env.clock.flush();
  return section;
}

function clickHard(section, key = "Yellow") {
  const el = section.querySelector(`[data-key="${key}"]`);
  assert.ok(el, `missing hard key ${key}`);
  el.dispatchEvent({ type: "click", target: el, detail: 0 });
}

function clickSoft(section, index = 0) {
  const el = section.querySelector(`[data-soft="${index}"]`);
  assert.ok(el, `missing on-screen button ${index}`);
  el.click();
}

describe("issue #785 sequence holds in the activity remote", () => {
  it("clicking Yellow sends one 1500 ms hold with renewals and one release", async () => {
    const section = await openRemote(makeConfig());
    clickHard(section);
    await env.clock.advance(1500);
    const digit = calls.filter((c) => c.command === "3");
    assert.deepEqual(digit.map((c) => [c.status, c.at]), [
      ["press", 0],
      ...Array.from({ length: 8 }, (_, i) => ["hold", i * 200]),
      ["release", 1500],
    ]);
    assert.equal(new Set(digit.map((c) => c.holdId)).size, 1);
    assert.ok(digit.every((c) => c.activityId === "100" && c.deviceId === "10" && c.functionId === "0"));
  });

  it("clicking the on-screen button sends the same hold and keeps a plain control plain", async () => {
    const section = await openRemote(makeConfig());
    clickSoft(section);
    await env.clock.advance(1500);
    const digit = calls.filter((c) => c.command === "3");
    assert.equal(digit.filter((c) => c.status === "press").length, 1);
    assert.ok(digit.filter((c) => c.status === "hold").length >= 7);
    assert.equal(digit.filter((c) => c.status === "release").length, 1);
    assert.equal(digit.at(-1).at - digit[0].at, 1500);

    calls.length = 0;
    const plain = makeConfig({ sequences: [sequence(501, "Plain", [command(10, "3", 1)]), sequence(502, "Other", [command(10, "4", 1)])] });
    const plainSection = await openRemote(plain);
    clickHard(plainSection);
    await env.clock.advance(300);
    assert.equal(calls.length, 1);
    assert.equal(calls[0].command, "3");
    assert.equal(calls[0].status, undefined);
    assert.equal(calls[0].holdId, undefined);
  });

  it("holds a Bluetooth step with the same press, lease and release path", async () => {
    const config = makeConfig({ sequences: [
      sequence(501, "Bluetooth three", [command(20, "3", 1, 1500, 32)]),
      sequence(502, "Other", [command(20, "4", 1, null, 32)]),
    ] });
    const section = await openRemote(config);
    clickHard(section);
    await env.clock.advance(1500);
    const digit = calls.filter((c) => c.command === "3");
    assert.equal(digit.filter((c) => c.status === "press").length, 1);
    assert.ok(digit.filter((c) => c.status === "hold").length >= 7);
    assert.equal(digit.filter((c) => c.status === "release").length, 1);
    assert.equal(digit.at(-1).at - digit[0].at, 1500);
    assert.ok(digit.every((c) => c.deviceId === "20" && c.activityId === "100"));
  });

  it("keeps an ordinary Volume pointer hold on the existing press, renewal and release path", async () => {
    const section = await openRemote(makeConfig());
    const volume = section.querySelector('[data-key="VolumeUp"]');
    assert.ok(volume, "missing VolumeUp hard key");
    volume.dispatchEvent({ type: "pointerdown", target: volume, pointerId: 1, pointerType: "mouse", button: 0 });
    await env.clock.advance(1500);
    volume.dispatchEvent({ type: "pointerup", target: volume, pointerId: 1, clientX: 10, clientY: 10 });
    await env.clock.advance(500);
    const held = calls.filter((c) => c.command === "VolumeUp");
    assert.deepEqual(held.map((c) => [c.status, c.at]), [
      ["press", 0],
      ...Array.from({ length: 8 }, (_, i) => ["hold", i * 200]),
      ["release", 1500],
    ]);
    assert.equal(new Set(held.map((c) => c.holdId)).size, 1);
  });

  it("keeps a network-only command on the single-send path even with Duration", async () => {
    const config = makeConfig({ sequences: [
      sequence(501, "Network", [command(11, "Net", 1, 1500, 64)]),
      sequence(502, "Other", [command(11, "Net", 1, null, 64)]),
    ] });
    const section = await openRemote(config);
    clickSoft(section);
    await env.clock.advance(300);
    assert.equal(calls.length, 1);
    assert.equal(calls[0].command, "Net");
    assert.equal(calls[0].deviceId, "11");
    assert.equal(calls[0].status, undefined);
    assert.equal(calls[0].holdId, undefined);
  });

  it("releases before the next step and preserves an explicit delay and the command gap", async () => {
    const config = makeConfig({ sequences: [
      sequence(501, "Hold then wait", [command(10, "3", 1, 1500), delay(1, 2), command(10, "4", 3)]),
      sequence(502, "Other", [command(10, "5", 1)]),
    ] });
    const section = await openRemote(config);
    clickHard(section);
    await env.clock.advance(3000);
    const three = calls.filter((c) => c.command === "3");
    const four = calls.filter((c) => c.command === "4");
    assert.equal(three.filter((c) => c.status === "release").length, 1);
    assert.equal(three.find((c) => c.status === "release").at, 1500);
    assert.equal(four.length, 1);
    assert.equal(four[0].at, 2750);
    assert.equal(four[0].status, undefined);
    assert.ok(calls.findIndex((c) => c.command === "3" && c.status === "release") < calls.findIndex((c) => c.command === "4"));
  });

  it("stops on a failed press without a release, renewals or later steps", async () => {
    failPress = true;
    const config = makeConfig({ sequences: [
      sequence(501, "Fail then continue", [command(10, "3", 1, 1500), command(10, "4", 2)]),
      sequence(502, "Other", [command(10, "5", 1)]),
    ] });
    const section = await openRemote(config);
    clickHard(section);
    await env.clock.advance(2500);
    const digit = calls.filter((c) => c.command === "3");
    assert.equal(digit.length, 1);
    assert.equal(digit[0].status, "press");
    assert.ok(digit[0].holdId);
    assert.equal(calls.filter((c) => c.command === "4").length, 0);
    assert.equal(calls.filter((c) => c.status === "release").length, 0);
    assert.match(section.querySelector("#remoteStatus").textContent, /error|failed|couldn't|not sent/i);
  });

  it("replacement releases only the old hold and never runs the old later step", async () => {
    const config = makeConfig({
      yellow: "501", soft: "502",
      sequences: [
        sequence(501, "Old", [command(10, "3", 1, 1500), command(10, "4", 2)]),
        sequence(502, "New", [command(10, "5", 1, 1500), command(10, "6", 2)]),
      ],
    });
    const section = await openRemote(config);
    clickHard(section);
    await env.clock.advance(500);
    clickSoft(section);
    await env.clock.advance(2300);
    const oldDigit = calls.filter((c) => c.command === "3");
    const newDigit = calls.filter((c) => c.command === "5");
    assert.equal(oldDigit.filter((c) => c.status === "press").length, 1);
    assert.equal(oldDigit.filter((c) => c.status === "release").length, 1);
    assert.equal(oldDigit.find((c) => c.status === "release").at, 500);
    assert.equal(oldDigit.filter((c) => c.status === "hold" && c.at > 500).length, 0);
    assert.equal(newDigit.filter((c) => c.status === "press").length, 1);
    assert.equal(newDigit.filter((c) => c.status === "release").length, 1);
    assert.equal(newDigit.find((c) => c.status === "release").at, 2000);
    assert.notEqual(oldDigit[0].holdId, newDigit[0].holdId);
    assert.equal(calls.filter((c) => c.command === "4").length, 0);
    assert.equal(calls.filter((c) => c.command === "6").length, 1);
    assert.equal(calls.find((c) => c.command === "6").at, 2250);
  });

  for (const [what, deviceId, transport] of [["an infrared", 10, 1], ["a Bluetooth", 20, 32]]) {
    it(`holds ${what} step for 1500 ms from the press's answer when that comes later than 1500 ms`, async () => {
      answer = (call) => (call.status === "press" ? later(2000) : null);
      const section = await openRemote(makeConfig({ sequences: [
        sequence(501, "Slow press", [command(deviceId, "3", 1, 1500, transport), command(deviceId, "4", 2, null, transport)]),
        sequence(502, "Other", [command(deviceId, "5", 1, null, transport)]),
      ] }));
      clickHard(section);
      await env.clock.advance(5000);
      const digit = calls.filter((c) => c.command === "3");
      assert.deepEqual(digit.map((c) => [c.status, c.at, c.answeredAt]), [
        ["press", 0, 2000],
        ...Array.from({ length: 8 }, (_, i) => ["hold", 2000 + i * 200, 2000 + i * 200]),
        ["release", 3500, 3500],
      ]);
      assert.equal(new Set(digit.map((c) => c.holdId)).size, 1);
      assert.deepEqual(calls.filter((c) => c.command === "4").map((c) => c.at), [3750]);
    });
  }

  it("a press that fails late starts no timer, renewal, release or later step", async () => {
    answer = (call) => (call.status === "press" ? later(2000, response(502, { ok: false, error: "press failed" })) : null);
    const section = await openRemote(makeConfig({ sequences: [
      sequence(501, "Fail then continue", [command(10, "3", 1, 1500), command(10, "4", 2)]),
      sequence(502, "Other", [command(10, "5", 1)]),
    ] }));
    clickHard(section);
    await env.clock.advance(2000);
    assert.equal(env.clock.pending(), 1, "only the failure notice's own timer is left");
    await env.clock.advance(10000);
    assert.deepEqual(calls.map((c) => [c.command, c.status, c.at]), [["3", "press", 0]]);
    assert.equal(section.querySelector("#remoteStatus").dataset.kind, "error");
    assert.equal(sendLogEntries().filter((e) => !e.ok).length, 1);
  });

  it("waits for a slow release, then keeps the command gap and the step order", async () => {
    answer = (call) => (call.status === "release" ? later(900) : null);
    const section = await openRemote(makeConfig({ sequences: [
      sequence(501, "Hold then two", [command(10, "3", 1, 1500), command(10, "4", 2), command(10, "5", 3)]),
      sequence(502, "Other", [command(10, "6", 1)]),
    ] }));
    clickHard(section);
    await env.clock.advance(2399);
    assert.deepEqual(calls.filter((c) => c.command !== "3"), [], "no later step while the release is pending");
    assert.notEqual(section.querySelector("#remoteStatus").dataset.kind, "ok");
    await env.clock.advance(2000);
    const releases = calls.filter((c) => c.status === "release");
    assert.deepEqual(releases.map((c) => [c.at, c.answeredAt]), [[1500, 2400]]);
    assert.deepEqual(calls.filter((c) => c.command !== "3").map((c) => [c.command, c.at]), [["4", 2650], ["5", 2900]]);
    assert.equal(section.querySelector("#remoteStatus").textContent, "Yellow: sent");
  });

  for (const [what, fail] of [
    ["is refused by the hub", () => response(502, { ok: false, error: "release failed" })],
    ["never reaches the hub", () => { throw new TypeError("fetch failed"); }],
  ]) {
    it(`stops the sequence and shows one failure when the release ${what}`, async () => {
      answer = (call) => (call.status === "release" ? later(900).then(fail) : null);
      const section = await openRemote(makeConfig({ sequences: [
        sequence(501, "Hold then four", [command(10, "3", 1, 1500), command(10, "4", 2)]),
        sequence(502, "Other", [command(10, "5", 1)]),
      ] }));
      const status = section.querySelector("#remoteStatus");
      clickHard(section);
      await env.clock.advance(2399);
      assert.deepEqual(calls.filter((c) => c.command !== "3"), [], "no later step while the release is pending");
      assert.notEqual(status.dataset.kind, "ok");
      await env.clock.advance(1);
      const timers = env.clock.pending();
      await env.clock.advance(5000);
      const next = calls.filter((c) => c.command !== "3").map((c) => [c.command, c.at]);
      assert.deepEqual({ next, kind: status.dataset.kind }, { next: [], kind: "error" }, "no later step and no success");
      assert.match(status.textContent, /^3 → LG TV · 3 · /);
      assert.equal(env.doc.querySelectorAll("#snackbars .is-error").length, 1);
      assert.equal(sendLogEntries().filter((e) => !e.ok).length, 1, "shown once");
      assert.equal(timers, 1, "only the failure notice's own timer was left");
      const digit = calls.filter((c) => c.command === "3");
      assert.deepEqual(digit.filter((c) => c.status === "release").map((c) => c.at), [1500]);
      assert.equal(digit.at(-1).status, "release", "no renewal after the release");
    });
  }

  it("shows one failure when the renewals and then the release fail", async () => {
    answer = (call) => (call.status === "hold" || call.status === "release" ? response(502, { ok: false, error: "hub gone" }) : null);
    const section = await openRemote(makeConfig({ sequences: [
      sequence(501, "Hold then four", [command(10, "3", 1, 1500), command(10, "4", 2)]),
      sequence(502, "Other", [command(10, "5", 1)]),
    ] }));
    clickHard(section);
    await env.clock.advance(5000);
    assert.deepEqual(calls.map((c) => [c.command, c.status, c.at]), [
      ["3", "press", 0], ["3", "hold", 0], ["3", "hold", 200], ["3", "hold", 400], ["3", "release", 400],
    ]);
    assert.equal(section.querySelector("#remoteStatus").dataset.kind, "error");
    assert.equal(sendLogEntries().filter((e) => !e.ok).length, 1, "shown once");
  });

  it("an ordinary Volume hold still ends quietly when its release fails", async () => {
    answer = (call) => (call.status === "release" ? response(502, { ok: false, error: "release failed" }) : null);
    const section = await openRemote(makeConfig());
    const volume = section.querySelector('[data-key="VolumeUp"]');
    volume.dispatchEvent({ type: "pointerdown", target: volume, pointerId: 1, pointerType: "mouse", button: 0 });
    await env.clock.advance(500);
    volume.dispatchEvent({ type: "pointerup", target: volume, pointerId: 1, clientX: 10, clientY: 10 });
    await env.clock.advance(5000);
    assert.equal(calls.filter((c) => c.status === "release").length, 1);
    assert.equal(calls.at(-1).status, "release");
    assert.equal(section.querySelector("#remoteStatus").dataset.kind, "ok");
    assert.equal(sendLogEntries().filter((e) => !e.ok).length, 0);
  });

  it("replacing a sequence whose press is pending releases that hold at its answer and leaves the new one alone", async () => {
    answer = (call) => (call.command !== "3" ? null : later(call.status === "press" ? 2000 : 100));
    const section = await openRemote(makeConfig({
      yellow: "501", soft: "502",
      sequences: [
        sequence(501, "Old", [command(10, "3", 1, 1500), command(10, "4", 2)]),
        sequence(502, "New", [command(10, "5", 1, 1500), command(10, "6", 2)]),
      ],
    }));
    clickHard(section);
    await env.clock.advance(500);
    clickSoft(section);
    await env.clock.advance(1500);
    // The press was just answered and its release is on its way.
    assert.equal(env.clock.pending(), 1, "only the release's own answer is due, no hold timer");
    await env.clock.advance(5000);
    const sent = (name) => calls.filter((c) => c.command === name).map((c) => [c.status, c.at]);
    assert.deepEqual(sent("3"), [["press", 0], ["release", 2000]]);
    assert.deepEqual(sent("4"), []);
    assert.deepEqual(sent("5"), [
      ["press", 2100],
      ...Array.from({ length: 8 }, (_, i) => ["hold", 2100 + i * 200]),
      ["release", 3600],
    ]);
    assert.deepEqual(sent("6"), [[undefined, 3850]]);
    assert.equal(env.clock.pending(), 0);
    const ids = (name) => [...new Set(calls.filter((c) => c.command === name).map((c) => c.holdId))];
    assert.equal(ids("3").length, 1);
    assert.equal(ids("5").length, 1);
    assert.notEqual(ids("3")[0], ids("5")[0]);
  });
});
