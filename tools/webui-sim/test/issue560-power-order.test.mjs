/* #560 (@Gazoonky, Elite, 2.6.0-rc4): in the advanced editor a stock
   activity's devices showed "Turns on step 2" for the first one, where the
   guided editor shows step 1. Logitech's configs and the guided editor count
   power order from 1; the advanced editor read the raw number as if it
   counted from 0, and its own reorder and add wrote numbers from 0, so a
   saved stock activity changed its way of counting. The view shows each
   device's place in the order, and writes numbers in the base the activity
   already uses. Also here: a hub message that ends with a full stop gets no
   second one in the save failure line. */
import { describe, it, beforeEach, afterEach } from "node:test";
import assert from "node:assert/strict";
import * as model from "../public/js/views/advanced-editor-model.js";

/* -- Minimal DOM + HTML parser so the real view module runs in Node -------------
   (the stub sprint5-tuning-default.test.mjs uses) */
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
  get isConnected() {
    let cur = this;
    while (cur) { if (cur === this.ownerDocument.documentElement) return true; cur = cur.parentNode; }
    return false;
  }
  appendChild(child) {
    if (child) {
      if (child.parentNode) child.remove();
      child.parentNode = this;
      this.children.push(child);
    }
    return child;
  }
  replaceChildren(...nodes) {
    this.children = [];
    this._text = "";
    for (const n of nodes) this.appendChild(n);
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
  contains(node) {
    let cur = node;
    while (cur) { if (cur === this) return true; cur = cur.parentNode; }
    return false;
  }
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
  const saved = {
    document: globalThis.document, window: globalThis.window, location: globalThis.location,
    fetch: globalThis.fetch, CustomEvent: globalThis.CustomEvent, localStorage: globalThis.localStorage,
    matchMedia: globalThis.matchMedia,
  };
  globalThis.document = doc;
  globalThis.CustomEvent = class CustomEvent { constructor(t, o = {}) { this.type = t; this.detail = o.detail; } };
  globalThis.localStorage = { getItem: () => null, setItem() {} };
  globalThis.matchMedia = () => ({ matches: false });
  globalThis.location = { hash: "#activities" };
  globalThis.window = { location: globalThis.location, addEventListener() {}, removeEventListener() {}, scrollTo() {} };
  return {
    doc,
    restore() {
      for (const [k, v] of Object.entries(saved)) {
        if (v === undefined) delete globalThis[k];
        else globalThis[k] = v;
      }
    },
  };
}

/* -- A stock hub: activities whose power order counts from 1 ------------------ */

const hard = (id, key) => ({ __type: "HardRemoteButton", ButtonId: id, ButtonKey: key, ButtonState: 1, FunctionGroupType: 0,
  ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: key, "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 }, ButtonLongPressAction: null, ButtonDoublePressAction: null });

const role = (dev, on, off = on) => ({ __type: "DisplayActivityRole", "DeviceId-": dev, "Id-": 1000 + dev, PowerOnOrder: on, PowerOffOrder: off, SelectedInput: null, NextDevicePowerOnDelay: null });

function seed() {
  const act = (id, name, order, roles) => ({ "Id-": id, Name: name, ActivityDisplayName: name, ActivityOrder: order, Type: 1, ActivityGroup: 1, Roles: roles, EnterActions: [], LeaveActions: [] });
  return {
    revision: "rev0",
    activityList: { Activities: [
      act(301, "Watch TV", 0, [role(10, 1), role(11, 2), role(12, 3)]),
      act(302, "Music", 1, [role(11, 0), role(12, 1)]),
    ] },
    mapList: { ButtonMaps: [
      // One Smart Control map per activity, as a stock hub has: the editor only saves a graph the hub accepts.
      ...[301, 302].map((id) => ({ __type: "ActivityButtonMap", "ButtonMapId-": 5000 + id, "ActivityId-": id, ButtonMapIdentifier: `16414Activity${id}`,
        "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001, Sequences: [], Buttons: [hard(2000 + id, "Menu")] })),
    ] },
    functionList: { FunctionMaps: [301, 302].map((id) => ({ __type: "ActivityFunctionMap", "ActivityId-": id, UIModeName: `Functions.UserConfigurator.${id}`, FunctionGroups: [] })) },
    deviceList: { DevicesWithFeatures: [
      { Device: { "Id-": 10, Name: "LG TV", Transport: 1 }, Commands: [{ Name: "Menu", "FunctionId-": 0 }] },
      { Device: { "Id-": 11, Name: "Amp", Transport: 1 }, Commands: [{ Name: "VolumeUp", "FunctionId-": 0 }] },
      { Device: { "Id-": 12, Name: "Blu-ray", Transport: 1 }, Commands: [{ Name: "Play", "FunctionId-": 0 }] },
    ] },
  };
}

/** The hub behind `fetch`: its server copy and every save it received. */
function wireFetch(start) {
  let server = structuredClone(start);
  const saves = [];
  globalThis.fetch = async (url, init = {}) => {
    const u = new URL(String(url), "http://hub.local");
    const reply = (status, body) => ({ ok: status >= 200 && status < 300, status, text: async () => JSON.stringify(body), json: async () => body });
    if (u.pathname === "/api/activity-config") return reply(200, { ...server, ok: true });
    if (u.pathname === "/api/remotes") return reply(200, { ok: true, remotes: [{ equadId: "16414" }] });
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

const settle = (ms = 30) => new Promise((r) => setTimeout(r, ms));

/** What each role's row says about its place, in list order: [["1", "1"], ...]. */
function places(section) {
  return section.querySelectorAll("[data-role]").map((row) => [
    row.querySelector('[data-order="PowerOnOrder"][data-dir="-1"]').parentNode.textContent.match(/Turns on step (\d+)/)?.[1],
    row.querySelector('[data-order="PowerOffOrder"][data-dir="-1"]').parentNode.textContent.match(/Turns off step (\d+)/)?.[1],
  ]);
}

const orders = (activity) => activity.Roles.map((r) => [r.PowerOnOrder, r.PowerOffOrder]);

describe("#560: the power order is shown as each device's place, from 1", () => {
  it("rolePositions: the place in the sorted order, whatever numbers the config holds", () => {
    const stock = [role(10, 1), role(11, 2), role(12, 3)];
    assert.deepEqual(model.rolePositions(stock, "PowerOnOrder"), [1, 2, 3]);
    assert.deepEqual(model.rolePositions([role(10, 0), role(11, 1)], "PowerOnOrder"), [1, 2], "an activity that counts from 0 shows the same places");
    assert.deepEqual(model.rolePositions([role(10, 1), role(11, 3), role(12, 2)], "PowerOnOrder"), [1, 3, 2], "the numbers, not the list, give the order");
    assert.deepEqual(model.rolePositions([role(10, 2), role(11, 5)], "PowerOnOrder"), [1, 2], "gaps in the numbers change nothing");
  });

  it("rolePositions: equal numbers keep their order in the list, and each order is its own", () => {
    const tied = [role(10, 1, 2), role(11, 1, 1), role(12, 1, 2)];
    assert.deepEqual(model.rolePositions(tied, "PowerOnOrder"), [1, 2, 3]);
    assert.deepEqual(model.rolePositions(tied, "PowerOffOrder"), [2, 1, 3]);
    assert.deepEqual(model.rolePositions([role(10), role(11)], "PowerOnOrder"), [1, 2], "missing numbers count as 0");
  });
});

describe("#560: reordering keeps the base the activity counts from", () => {
  const stock = () => [role(10, 1), role(11, 2), role(12, 3)];

  it("a 1-based stock activity stays 1-based after a move", () => {
    const roles = stock();
    model.moveRole(roles, 2, "PowerOnOrder", -1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [1, 3, 2]);
    assert.deepEqual(roles.map((r) => r.PowerOffOrder), [1, 2, 3], "the other order is not written");
    model.moveRole(roles, 0, "PowerOnOrder", 1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [2, 3, 1]);
  });

  it("a 0-based activity stays 0-based", () => {
    const roles = [role(10, 0), role(11, 1), role(12, 2)];
    model.moveRole(roles, 2, "PowerOnOrder", -1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [0, 2, 1]);
  });

  it("a new role goes one past the last, in the same base", () => {
    assert.equal(model.nextOrder(stock(), "PowerOnOrder"), 4);
    assert.equal(model.nextOrder([role(10, 0), role(11, 1)], "PowerOnOrder"), 2);
    assert.equal(model.nextOrder([], "PowerOnOrder"), 1, "the first device of an activity with none counts from 1, as the guided editor's does");
  });

  it("a config that mixes the two counts from 0, as it already did", () => {
    const roles = [role(10, 0), role(11, 1), role(12, 2)];
    model.moveRole(roles, 0, "PowerOnOrder", 1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [1, 0, 2]);
    assert.equal(model.nextOrder(roles, "PowerOnOrder"), 3);
  });
});

describe("#560: the advanced editor's Setup tab", () => {
  let env;
  let hub;
  let section;
  let wire;

  async function open(id) {
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    hub = await import("../public/js/state.js");
    wire = wireFetch(seed());
    hub.state.config = structuredClone(wire.server());
    hub.state.configLoaded = true;
    hub.state.configError = null;
    section = env.doc.createElement("section");
    env.doc.body.appendChild(section);
    await createAdvancedEditorView(section).onShow();
    section.querySelector(`[data-select="${id}"]`)?.click();
    await settle();
  }

  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  it("shows a stock activity's first device as step 1, as the guided editor does", async () => {
    await open("301");
    assert.deepEqual(places(section), [["1", "1"], ["2", "2"], ["3", "3"]]);
  });

  it("an activity that counts from 0 shows the same places", async () => {
    await open("302");
    assert.deepEqual(places(section), [["1", "1"], ["2", "2"]]);
  });

  it("moving a device keeps a stock activity counting from 1, and the places follow", async () => {
    await open("301");
    section.querySelector('[data-role="2"] [data-order="PowerOnOrder"][data-dir="-1"]').click();
    assert.deepEqual(places(section), [["1", "1"], ["3", "2"], ["2", "3"]]);
    section.querySelector('[data-act="save"]').click();
    await settle();
    const [tv, music] = wire.server().activityList.Activities;
    assert.deepEqual(orders(tv), [[1, 1], [3, 2], [2, 3]]);
    assert.deepEqual(orders(music), [[0, 0], [1, 1]], "an activity that wasn't edited is sent as it was");
  });

  it("a device added to a stock activity gets the next number from 1", async () => {
    await open("301");
    section.querySelector('[data-act="addrole"]').click();
    assert.deepEqual(places(section), [["1", "1"], ["2", "2"], ["3", "3"], ["4", "4"]]);
    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.deepEqual(orders(wire.server().activityList.Activities[0]), [[1, 1], [2, 2], [3, 3], [4, 4]]);
  });

  it("a 0-based activity stays 0-based after a move and an added device", async () => {
    await open("302");
    section.querySelector('[data-role="1"] [data-order="PowerOffOrder"][data-dir="-1"]').click();
    section.querySelector('[data-act="addrole"]').click();
    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.deepEqual(orders(wire.server().activityList.Activities[1]), [[0, 1], [1, 0], [2, 2]]);
  });
});

describe("#560: the save failure line", () => {
  const err = (status, message) => Object.assign(new Error(message), { status });
  const refused = async (message) => {
    const config = { ...seed(), revision: "r1" };
    const m = model.createModel({
      hub: { config: () => config, refresh: async () => {}, reload: async () => {} },
      api: { saveActivity: async () => { throw err(400, message); } },
    });
    m.open(301);
    m.apply((d) => { d.activity.Name = "TV"; });
    return m.save();
  };

  it("a hub message that ends with a full stop gets no second one", async () => {
    const r = await refused("The hub refused the save.");
    assert.equal(r.message, "Not saved: The hub refused the save. Your changes are still here.");
  });

  it("a hub message without one still gets its stop", async () => {
    const r = await refused("body must contain activityList");
    assert.equal(r.message, "Not saved: body must contain activityList. Your changes are still here.");
  });
});

describe("Advanced Editor unchanged save", () => {
  let env;
  let wire;
  let section;

  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  it("says there is nothing to save and sends no POST", async () => {
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const hub = await import("../public/js/state.js");
    wire = wireFetch(seed());
    hub.state.config = structuredClone(wire.server());
    hub.state.configLoaded = true;
    hub.state.configError = null;
    section = env.doc.createElement("section");
    env.doc.body.appendChild(section);
    await createAdvancedEditorView(section).onShow();
    section.querySelector('[data-select="301"]').click();
    await settle();
    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.equal(wire.saves.length, 0);
    assert.equal(section.querySelector("[data-status]").textContent, "No changes to save.");
    assert.match(env.doc.querySelector("#snackbars").textContent, /No changes to save\./);
  });
});
