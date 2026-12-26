// Regression tests for Item 1 (Sprint 5): setting Hold (Separate Hold &
// Standard) on a key's FIRST command across the new Advanced Editor (#571),
// Touch editor / on-screen buttons (#touch), and Wizard (#wizard), for a hard
// key, an on-screen button, and a digit, plus the MapList wire contract.
import { describe, it, beforeEach, afterEach } from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { tmpdir } from "node:os";

/* -- Minimal DOM + HTML parser so real view modules run in Node ------------- */

const decodeEntities = (s) => String(s ?? "")
  .replace(/&quot;/g, '"').replace(/&apos;/g, "'").replace(/&#39;/g, "'")
  .replace(/&lt;/g, "<").replace(/&gt;/g, ">").replace(/&amp;/g, "&");

const VOID_TAGS = new Set(["area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"]);

function selectorMatch(node, sel) {
  if (!node || node.nodeType !== 1) return false;
  // Support chained simple selectors like `[data-button="0"] [data-press="Hold"]`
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
    } else if (rest.startsWith(":not(:disabled)")) {
      if (node.disabled) return false;
      rest = rest.slice(15);
    } else if (rest.startsWith(":last-of-type")) {
      const siblings = (node.parentNode?.children ?? []).filter((c) => c.tagName === node.tagName);
      if (siblings[siblings.length - 1] !== node) return false;
      rest = rest.slice(13);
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
  add(...n) { const s = this._set(); for (const x of n) for (const p of String(x).split(/\s+/)) if (p) s.add(p); this._save(s); }
  remove(...n) { const s = this._set(); for (const x of n) s.delete(x); this._save(s); }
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
    this.attributes = Object.assign(new Map(), {
      [Symbol.iterator]: () => [...this.attributes.entries()].map(([name, value]) => ({ name, value }))[Symbol.iterator](),
    });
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
  set value(v) {
    this._value = String(v ?? "");
    this.setAttribute("value", this._value);
  }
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
  get textContent() {
    if (this.children.length) return this.children.map((c) => c.textContent).join("");
    return this._text;
  }
  set innerHTML(html) {
    this.children = [];
    this._text = "";
    parseHtmlInto(this, String(html ?? ""));
  }
  get innerHTML() {
    return this.children.map((c) => c._serialize()).join("") || this._text;
  }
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
  changeValue(val) {
    this.value = val;
    this.dispatchEvent({ type: "change", target: this });
  }
  inputValue(val) {
    this.value = val;
    this.dispatchEvent({ type: "input", target: this });
  }
  showModal() { this.open = true; }
  scrollIntoView() {}
  close() {
    this.open = false;
    for (const fn of this.listeners.get("close") ?? []) fn({ type: "close", target: this });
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
        const textNode = { nodeType: 3, parentNode: stack[stack.length - 1], _text: txt, get textContent() { return this._text; }, _serialize() { return this._text; }, children: [] };
        stack[stack.length - 1].children.push(textNode);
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
    while ((am = attrRe.exec(rawAttrs))) {
      el.setAttribute(am[1], decodeEntities(am[2] ?? am[3] ?? am[4] ?? ""));
    }
    stack[stack.length - 1].appendChild(el);
    if (!VOID_TAGS.has(tag) && !rawAttrs.trimEnd().endsWith("/")) stack.push(el);
  }
}

function installDom() {
  const doc = {
    activeElement: null,
    listeners: new Map(),
    createElement: (tag) => new DomElement(tag, doc),
    addEventListener(ev, fn) { if (!this.listeners.has(ev)) this.listeners.set(ev, []); this.listeners.get(ev).push(fn); },
    dispatchEvent(event) { for (const fn of this.listeners.get(event.type) ?? []) fn(event); },
    getElementById(id) { return this.body.querySelector(`#${id}`); },
    querySelector(s) { return this.body.querySelector(s); },
    querySelectorAll(s) { return this.body.querySelectorAll(s); },
  };
  doc.documentElement = new DomElement("html", doc);
  doc.body = new DomElement("body", doc);
  doc.documentElement.appendChild(doc.body);
  doc.body.innerHTML = `<div id="appBar"></div><div id="snackbars"></div><main id="main"></main>`;

  const saved = {
    document: globalThis.document,
    window: globalThis.window,
    location: globalThis.location,
    CSS: globalThis.CSS,
    fetch: globalThis.fetch,
    CustomEvent: globalThis.CustomEvent,
    localStorage: globalThis.localStorage,
    matchMedia: globalThis.matchMedia,
  };
  globalThis.document = doc;
  globalThis.CSS = { escape: (s) => String(s).replace(/["\\]/g, "\\$&") };
  globalThis.CustomEvent = class CustomEvent { constructor(t, o = {}) { this.type = t; this.detail = o.detail; } };
  globalThis.localStorage = { getItem: () => null, setItem() {} };
  globalThis.matchMedia = () => ({ matches: false });
  globalThis.location = { hash: "#activities" };
  globalThis.window = {
    location: globalThis.location,
    addEventListener() {},
    removeEventListener() {},
    scrollTo() {},
  };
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

function makeConfig() {
  return {
    ok: true,
    revision: "rev1",
    activityList: {
      Activities: [{
        "Id-": 100, Name: "Watch TV", ActivityDisplayName: "Watch TV", ActivityOrder: 0, Type: 1, ActivityGroup: 1,
        IsTuningDefault: true, EnterActions: [], LeaveActions: [],
        Roles: [
          { __type: "DisplayActivityRole", "DeviceId-": 10, "Id-": 9001, PowerOnOrder: 0, PowerOffOrder: 0, SelectedInput: null, NextDevicePowerOnDelay: null },
          { __type: "ChannelChangingActivityRole", "DeviceId-": 10, "Id-": 9002, PowerOnOrder: 0, PowerOffOrder: 0, SelectedInput: null, NextDevicePowerOnDelay: null },
        ],
      }],
    },
    mapList: {
      ButtonMaps: [
        {
          __type: "ActivityButtonMap", "ButtonMapId-": 5001, "ActivityId-": 100, ButtonMapIdentifier: "16414Activity100",
          "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001, Sequences: [],
          Buttons: [
            { __type: "HardRemoteButton", ButtonId: 2001, ButtonKey: "VolumeUp", ButtonState: 1, FunctionGroupType: 0, ButtonAction: null, ButtonLongPressAction: null, ButtonDoublePressAction: null },
            { __type: "HardRemoteButton", ButtonId: 2002, ButtonKey: "Number1", ButtonState: 1, FunctionGroupType: 2, ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "1", "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 }, ButtonLongPressAction: null, ButtonDoublePressAction: null },
          ],
        },
        {
          __type: "ActivityButtonMap", "ButtonMapId-": 5002, "ActivityId-": 100, ButtonMapIdentifier: "16417Activity100",
          "RemoteId-": 8001, "SurfaceId-": 7101, "ButtonMapSurfaceId-": 7101, Sequences: [],
          Buttons: [
            { __type: "SoftRemoteButton", ButtonId: 2011, FunctionGroupType: 0, ButtonState: 1, TextOnRemote: "Custom", MenuItem: { IndexInMenu: 0, MenuName: "Activity.100" }, ButtonAction: null, ButtonLongPressAction: null, ButtonDoublePressAction: null },
            { __type: "SoftRemoteButton", ButtonId: 2012, FunctionGroupType: 2, ButtonState: 1, TextOnRemote: "1", MenuItem: { IndexInMenu: 0, MenuName: "Activity.100" }, ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "1", "FunctionId-": 0, Order: 0, EventType: 0, Id: 0 }, ButtonLongPressAction: null, ButtonDoublePressAction: null },
          ],
        },
        {
          __type: "RootButtonMap", "ButtonMapId-": 5000, ButtonMapIdentifier: "16414Root",
          "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001,
          Buttons: [
            { __type: "HardRemoteButton", ButtonId: 2099, ButtonKey: "WatchTVActivity", ButtonState: 1, FunctionGroupType: 0, ButtonAction: { __type: "ButtonActivityAction", "ActivityId-": 100, Order: 0, EventType: 1, Id: 0 }, ButtonLongPressAction: null, ButtonDoublePressAction: null },
          ],
        },
      ],
    },
    functionList: { FunctionMaps: [{ __type: "ActivityFunctionMap", "ActivityId-": 100, UIModeName: "Functions.UserConfigurator.100", FunctionGroups: [] }] },
    deviceList: {
      DevicesWithFeatures: [
        { Device: { "Id-": 10, Name: "LG TV", Transport: 1 }, Commands: [{ Name: "1", "FunctionId-": 0 }, { Name: "VolumeUp", "FunctionId-": 0 }, { Name: "Home", "FunctionId-": 0 }, { Name: "PowerToggle", "FunctionId-": 0 }] },
      ],
    },
  };
}

function wireHubFetch(seed, hubModule) {
  let server = structuredClone(seed);
  const saves = [];
  globalThis.fetch = async (url, init = {}) => {
    const path = String(url).replace(/^https?:\/\/[^/]+/, "");
    const reply = (status, body) => ({
      ok: status >= 200 && status < 300,
      status,
      text: async () => JSON.stringify(body),
      json: async () => body,
    });
    if (path === "/api/activity-config") return reply(200, { ...server, ok: true });
    if (path === "/api/remotes") return reply(200, { ok: true, remotes: [{ equadId: "16414" }, { equadId: "16417" }] });
    if (path === "/api/activity-save") {
      const body = JSON.parse(init.body);
      saves.push(body);
      server = { ...server, activityList: body.activityList, mapList: body.mapList, functionList: body.functionList, revision: `rev${saves.length + 1}` };
      return reply(200, { ok: true, revision: server.revision });
    }
    return reply(404, { ok: false });
  };
  hubModule.state.config = structuredClone(server);
  hubModule.state.configLoaded = true;
  hubModule.state.configError = null;
  return { getServer: () => server, saves };
}

describe("Item 1: Hold on first command (Separate Hold & Standard) across editors", () => {
  let env;
  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  it("Advanced Editor (#571): clicking Hold opens the Hold tab, and first command supports Separate Hold & Standard on hard key, on-screen button, and digit", async () => {
    const hub = await import("../public/js/state.js");
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const { getServer } = wireHubFetch(makeConfig(), hub);

    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    const view = createAdvancedEditorView(section);
    await view.onShow({ args: ["100"] });

    // Switch to Buttons tab.
    section.querySelector('[data-tab="buttons"]').click();

    // 1. Clicking Hold directly on hard digit Number1 must open Hold tab (not Press).
    section.querySelector('[data-button="1"] [data-press="ButtonLongPressAction"]').click();
    let sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    assert.equal(
      sheet.querySelector('[data-pick-tab="ButtonLongPressAction"]').getAttribute("aria-selected"),
      "true",
      "Hold pill must open on Hold tab",
    );
    // Pick "Home" on Hold -> Separate Hold on digit Number1!
    const homeRow = sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.includes("Home"));
    assert.ok(homeRow);
    homeRow.click();
    sheet.querySelector('[data-pick="done"]').click();

    // 2. Unmapped hard key VolumeUp (first command): Press -> stay open -> Hold tab -> Home (Separate Hold).
    section.querySelector('[data-button="0"] [data-press="ButtonAction"]').click();
    sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    assert.equal(sheet.querySelector('[data-pick-tab="ButtonAction"]').getAttribute("aria-selected"), "true");
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.includes("VolumeUp")).click();
    // Switch to Hold tab right in the open picker for Separate Hold:
    sheet.querySelector('[data-pick-tab="ButtonLongPressAction"]').click();
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.includes("Home")).click();
    sheet.querySelector('[data-pick="done"]').click();

    // 3. Switch to 16417 Touch map -> unmapped FGT0 on-screen button ("Custom"): first command -> Standard (Hold: Nothing).
    section.querySelectorAll("[data-surface]").find((b) => b.textContent.includes("16417Activity100")).click();
    section.querySelector('[data-button="0"] [data-press="ButtonAction"]').click();
    sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.includes("1")).click();
    // Clicking Hold shows Nothing is already selected (Standard). Switch to Hold -> Separate Hold -> pick PowerToggle -> Done:
    sheet.querySelector('[data-pick-tab="ButtonLongPressAction"]').click();
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.includes("PowerToggle")).click();
    sheet.querySelector('[data-pick="done"]').click();
    // And verify clicking Hold directly on that same FGT0 button then switching back to Standard ("Nothing"):
    section.querySelector('[data-button="0"] [data-press="ButtonLongPressAction"]').click();
    sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    assert.equal(sheet.querySelector('[data-pick-tab="ButtonLongPressAction"]').getAttribute("aria-selected"), "true");
    sheet.querySelectorAll("[data-pick-extra]").find((r) => r.textContent.includes("Nothing")).click();
    sheet.querySelector('[data-pick="done"]').click();

    // Check FGT2 numpad warning note on Hold tab:
    section.querySelector('[data-button="1"] [data-press="ButtonLongPressAction"]').click();
    sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    assert.match(sheet.querySelector("[data-pick-now]").textContent, /123 number pad/);
    sheet.querySelector('[data-pick="done"]').click();

    // Save!
    section.querySelector('[data-act="save"]').click();
    await new Promise((r) => setTimeout(r, 10));
    const smart = getServer().mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16414Activity100");
    assert.equal(smart.Buttons[0].ButtonAction.CommandName, "VolumeUp");
    assert.equal(smart.Buttons[0].ButtonAction.EventType, 1);
    assert.equal(smart.Buttons[0].ButtonLongPressAction.CommandName, "Home");
    assert.equal(smart.Buttons[0].ButtonLongPressAction.EventType, 2);
    assert.equal(smart.Buttons[1].ButtonAction.CommandName, "1");
    assert.equal(smart.Buttons[1].FunctionGroupType, 2);
    assert.equal(smart.Buttons[1].ButtonLongPressAction.CommandName, "Home");
    assert.equal(smart.Buttons[1].ButtonLongPressAction.EventType, 2);

    const touch = getServer().mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16417Activity100");
    assert.equal(touch.Buttons[0].ButtonAction.CommandName, "1");
    assert.equal(touch.Buttons[0].ButtonAction.EventType, 0);
    assert.equal(touch.Buttons[0].ButtonLongPressAction, null);
  });

  it("Touch editor (#touch): on-screen button (including digit) and hard key support Separate Hold & Standard on first command, and validate against Lua", async () => {
    const hub = await import("../public/js/state.js");
    const { createTouchScreenView } = await import("../public/js/views/touch-screen.js");
    const { getServer } = wireHubFetch(makeConfig(), hub);

    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    const view = createTouchScreenView(section);
    await view.onShow({ args: ["100"] });

    // A. On-screen digit with Separate Hold on first command:
    section.querySelector('[data-act="add"]').click();
    let sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.trim() === "1").click();
    sheet.querySelector('[data-mode="custom"]').click();
    sheet.querySelectorAll("[data-long-command]").find((r) => r.textContent.includes("Home")).click();
    sheet.querySelector('[data-sheet="done"]').click();

    // B. On-screen button with Standard on first command:
    section.querySelector('[data-act="add"]').click();
    sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.includes("PowerToggle")).click();
    sheet.querySelector('[data-mode="standard"]').click();
    sheet.querySelector('[data-sheet="done"]').click();

    // C. Hard key (Red) with Custom Hold on first command:
    section.querySelector('[data-tab="hard"]').click();
    section.querySelector('[data-act="hadd"]').click();
    sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    sheet.querySelector("[data-h-key]").changeValue("Red");
    sheet.querySelectorAll("[data-h-cmd]").find((r) => r.textContent.includes("VolumeUp")).click();
    sheet.querySelector('[data-h-modebtn="custom"]').click();
    sheet.querySelectorAll("[data-h-long-command]").find((r) => r.textContent.includes("Home")).click();
    sheet.querySelector('[data-h="done"]').click();

    section.querySelector('[data-act="save"]').click();
    await new Promise((r) => setTimeout(r, 10));
    const server = getServer();
    const touch = server.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16417Activity100");
    const digitBtn = touch.Buttons.find((b) => b.TextOnRemote === "1" && b.FunctionGroupType === 0);
    assert.ok(digitBtn, "ordinary FGT0 on-screen digit added");
    assert.equal(digitBtn.ButtonAction.CommandName, "1");
    assert.equal(digitBtn.ButtonAction.EventType, 0);
    assert.equal(digitBtn.ButtonLongPressAction.CommandName, "Home");
    assert.equal(digitBtn.ButtonLongPressAction.EventType, 2);

    const stdBtn = touch.Buttons.find((b) => b.TextOnRemote === "Power Toggle" && b.FunctionGroupType === 0);
    assert.ok(stdBtn);
    assert.equal(stdBtn.ButtonLongPressAction, null);

    const redBtn = touch.Buttons.find((b) => b.ButtonKey === "Red" && b.__type === "HardRemoteButton");
    assert.equal(redBtn.ButtonAction.EventType, 1);
    assert.equal(redBtn.ButtonLongPressAction.CommandName, "Home");
    assert.equal(redBtn.ButtonLongPressAction.EventType, 2);

    // Lua validateGraph contract check:
    const probe = spawnSync("luajit", ["-v"]);
    if (!probe.error && probe.status === 0) {
      const dir = mkdtempSync(join(tmpdir(), "sprint5-lua-"));
      try {
        const cases = [{
          name: "touch-first-hold-digit",
          oldMapList: makeConfig().mapList,
          graph: { activityList: server.activityList, mapList: server.mapList, functionList: server.functionList, deviceList: server.deviceList },
        }];
        const p = join(dir, "cases.json");
        writeFileSync(p, JSON.stringify(cases));
        const out = execFileSync("luajit", ["tools/touch-validator/codexactivity-contract-run.lua", p], { encoding: "utf8" });
        assert.match(out, /touch-first-hold-digit\tok/);
      } finally {
        rmSync(dir, { recursive: true, force: true });
      }
    }
  });

  it("Wizard (#wizard): setting Hold on a key's first command works with Separate Hold and Standard for hard key and digit", async () => {
    const hub = await import("../public/js/state.js");
    const { createWizardView } = await import("../public/js/views/wizard.js");
    const { getServer } = wireHubFetch(makeConfig(), hub);

    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    const view = createWizardView(section);
    await view.onShow({ args: ["100"] });

    // Jump to Buttons step (step 3 in wizard = data-go="3")
    section.querySelector('[data-go="3"]').click();

    // Unmapped hard key Green -> first command -> Hold is different -> Home:
    section.querySelector('[data-key="Green"]').click();
    let sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.includes("VolumeUp")).click();
    // Stays open on first command (#384):
    assert.ok(env.doc.querySelector("dialog.pick-sheet"), "sheet stays open after first command");
    sheet.querySelector('[data-pick-modebtn="custom"]').click();
    assert.equal(sheet.querySelector('[data-pick-tab="hold"]').getAttribute("aria-selected"), "true");
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.includes("Home")).click();
    assert.equal(env.doc.querySelector("dialog.pick-sheet"), null);

    // Clear Number1 then set first command -> Standard:
    section.querySelector('[data-key="Number1"]').click();
    sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    sheet.querySelector('[data-pick="clear"]').click();
    section.querySelector('[data-key="Number1"]').click();
    sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.trim() === "1").click();
    assert.ok(env.doc.querySelector("dialog.pick-sheet"), "sheet stays open on Number1 first command");
    sheet.querySelector('[data-pick-modebtn="standard"]').click();
    assert.equal(env.doc.querySelector("dialog.pick-sheet"), null);

    section.querySelector('[data-go="4"]').click();
    section.querySelector('[data-act="next"]').click();
    await new Promise((r) => setTimeout(r, 10));
    const smart = getServer().mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16414Activity100");
    const green = smart.Buttons.find((b) => b.ButtonKey === "Green");
    assert.equal(green.ButtonAction.CommandName, "VolumeUp");
    assert.equal(green.ButtonLongPressAction.CommandName, "Home");
    assert.equal(green.ButtonLongPressAction.EventType, 2);
    const num1 = smart.Buttons.find((b) => b.ButtonKey === "Number1");
    assert.equal(num1.ButtonAction.CommandName, "1");
    assert.equal(num1.FunctionGroupType, 2);
    assert.equal(num1.ButtonLongPressAction, null);
  });
});

describe("hard-key hold removal", () => {
  let env;
  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  const separateHold = {
    __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "Home", "FunctionId-": 0,
    Order: 0, EventType: 2, Id: 0,
  };

  function configWithHardKey(hold = null) {
    const config = makeConfig();
    const map = config.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16417Activity100");
    map.Buttons.push({
      __type: "HardRemoteButton", ButtonId: 2013, ButtonKey: "VolumeUp", ButtonState: 1, FunctionGroupType: 0,
      ButtonAction: {
        __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "VolumeUp", "FunctionId-": 0,
        Order: 0, EventType: 1, Id: 0,
      },
      ButtonLongPressAction: hold,
      ButtonDoublePressAction: null,
    });
    return config;
  }

  async function openHardKey(config) {
    const hub = await import("../public/js/state.js");
    const { createTouchScreenView } = await import("../public/js/views/touch-screen.js");
    const { getServer } = wireHubFetch(config, hub);
    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    await createTouchScreenView(section).onShow({ args: ["100"] });
    section.querySelector('[data-tab="hard"]').click();
    section.querySelector('[data-hedit="VolumeUp"]').click();
    const sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    return { section, sheet, getServer };
  }

  async function save(section) {
    section.querySelector('[data-act="save"]').click();
    await new Promise((resolve) => setTimeout(resolve, 10));
  }

  function savedHardKey(getServer) {
    return getServer().mapList.ButtonMaps
      .find((m) => m.ButtonMapIdentifier === "16417Activity100")
      .Buttons.find((b) => b.__type === "HardRemoteButton" && b.ButtonKey === "VolumeUp");
  }

  it("removes a separate hold, saves Standard, and hides the control when no hold remains", async () => {
    const { section, sheet, getServer } = await openHardKey(configWithHardKey(separateHold));
    sheet.querySelector('[data-h-modebtn="standard"]').click();
    assert.equal(sheet.querySelector('[data-h-modebtn="custom"]').getAttribute("aria-pressed"), "true");
    const remove = sheet.querySelector("[data-h-clear-hold]");
    assert.ok(remove, "Remove hold is available for a separate hold");
    assert.notEqual(remove.style.display, "none");
    remove.click();
    assert.equal(sheet.querySelector('[data-h-modebtn="standard"]').getAttribute("aria-pressed"), "true");
    sheet.querySelector('[data-h="done"]').click();
    await save(section);
    assert.equal(savedHardKey(getServer).ButtonLongPressAction, null);

    section.querySelector('[data-hedit="VolumeUp"]').click();
    const reopened = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    reopened.querySelector('[data-h-modebtn="custom"]').click();
    const absent = reopened.querySelector("[data-h-clear-hold]");
    assert.ok(!absent || absent.style.display === "none");
    reopened.querySelector('[data-h-modebtn="oneShot"]').click();
    reopened.querySelector('[data-h-modebtn="custom"]').click();
    const selfLong = reopened.querySelector("[data-h-clear-hold]");
    assert.ok(!selfLong || selfLong.style.display === "none");
  });

  it("allows One-shot after removing a separate hold", async () => {
    const { section, sheet, getServer } = await openHardKey(configWithHardKey(separateHold));
    const remove = sheet.querySelector("[data-h-clear-hold]");
    assert.ok(remove, "Remove hold is available for a separate hold");
    remove.click();
    sheet.querySelector('[data-h-modebtn="oneShot"]').click();
    assert.equal(sheet.querySelector('[data-h-modebtn="oneShot"]').getAttribute("aria-pressed"), "true");
    sheet.querySelector('[data-h="done"]').click();
    await save(section);
    const saved = savedHardKey(getServer);
    assert.equal(saved.ButtonAction.CommandName, "VolumeUp");
    assert.equal(saved.ButtonLongPressAction.CommandName, "VolumeUp");
    assert.equal(saved.ButtonLongPressAction.EventType, 2);
  });

  /* #828: Custom Hold chosen before a hold is picked stays Custom Hold. */
  const pressRow = (sheet, name) => sheet.querySelectorAll("[data-h-cmd]").find((r) => r.getAttribute("data-h-cmd") === name);
  const holdRow = (sheet, name) => sheet.querySelectorAll("[data-h-long-command]").find((r) => r.getAttribute("data-h-long-command") === name);
  function assertWaitingForHold(sheet) {
    assert.equal(sheet.querySelector('[data-h-modebtn="custom"]').getAttribute("aria-pressed"), "true");
    assert.notEqual(sheet.querySelector("[data-h-long]").style.display, "none");
    assert.equal(sheet.querySelector('[data-h="done"]').disabled, true);
  }

  it("Custom Hold, then a press, keeps Custom Hold until a hold is picked, and saves both (#828)", async () => {
    const config = configWithHardKey();
    const double = { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "Home", "FunctionId-": 0, Order: 0, EventType: 3, Id: 0 };
    config.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16417Activity100")
      .Buttons.find((b) => b.ButtonKey === "VolumeUp").ButtonDoublePressAction = double;
    const { section, sheet, getServer } = await openHardKey(config);
    assert.equal(sheet.querySelector('[data-h-modebtn="standard"]').getAttribute("aria-pressed"), "true");
    sheet.querySelector('[data-h-modebtn="custom"]').click();
    pressRow(sheet, "1").click();
    assertWaitingForHold(sheet);
    holdRow(sheet, "Home").click();
    assert.equal(sheet.querySelector('[data-h-modebtn="custom"]').getAttribute("aria-pressed"), "true");
    sheet.querySelector('[data-h="done"]').click();
    await save(section);
    const saved = savedHardKey(getServer);
    assert.equal(saved.ButtonAction.CommandName, "1");
    assert.equal(saved.ButtonAction.EventType, 1);
    assert.equal(saved.ButtonLongPressAction.CommandName, "Home");
    assert.equal(saved.ButtonLongPressAction.EventType, 2);
    assert.deepEqual(saved.ButtonDoublePressAction, double);

    section.querySelector('[data-hedit="VolumeUp"]').click();
    const reopened = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    assert.equal(reopened.querySelector('[data-h-modebtn="custom"]').getAttribute("aria-pressed"), "true");
    assert.match(reopened.querySelector("[data-h-now]").textContent, /· 1 \+ Hold .*Home/);
  });

  it("Custom Hold, then a hold, then a press saves both (#828)", async () => {
    const { section, sheet, getServer } = await openHardKey(configWithHardKey());
    sheet.querySelector('[data-h-modebtn="custom"]').click();
    holdRow(sheet, "Home").click();
    pressRow(sheet, "1").click();
    assert.equal(sheet.querySelector('[data-h-modebtn="custom"]').getAttribute("aria-pressed"), "true");
    assert.equal(sheet.querySelector('[data-h="done"]').disabled, false);
    sheet.querySelector('[data-h="done"]').click();
    await save(section);
    const saved = savedHardKey(getServer);
    assert.equal(saved.ButtonAction.CommandName, "1");
    assert.equal(saved.ButtonAction.EventType, 1);
    assert.equal(saved.ButtonLongPressAction.CommandName, "Home");
    assert.equal(saved.ButtonLongPressAction.EventType, 2);

    section.querySelector('[data-hedit="VolumeUp"]').click();
    const reopened = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    assert.equal(reopened.querySelector('[data-h-modebtn="custom"]').getAttribute("aria-pressed"), "true");
    assert.match(reopened.querySelector("[data-h-now]").textContent, /· 1 \+ Hold .*Home/);
  });

  it("Custom Hold, then PowerToggle, stays Custom Hold; One-shot chosen after still saves the self-hold (#828)", async () => {
    const { section, sheet, getServer } = await openHardKey(configWithHardKey());
    sheet.querySelector('[data-h-modebtn="custom"]').click();
    pressRow(sheet, "PowerToggle").click();
    assertWaitingForHold(sheet);
    sheet.querySelector('[data-h-modebtn="oneShot"]').click();
    assert.equal(sheet.querySelector('[data-h-modebtn="oneShot"]').getAttribute("aria-pressed"), "true");
    assert.equal(sheet.querySelector('[data-h="done"]').disabled, false);
    sheet.querySelector('[data-h="done"]').click();
    await save(section);
    const saved = savedHardKey(getServer);
    assert.equal(saved.ButtonAction.CommandName, "PowerToggle");
    assert.equal(saved.ButtonAction.EventType, 1);
    assert.equal(saved.ButtonLongPressAction.CommandName, "PowerToggle");
    assert.equal(saved.ButtonLongPressAction.EventType, 2);
  });

  it("Remove hold, then a press, still saves no hold (#828)", async () => {
    const { section, sheet, getServer } = await openHardKey(configWithHardKey(separateHold));
    sheet.querySelector("[data-h-clear-hold]").click();
    pressRow(sheet, "1").click();
    assert.equal(sheet.querySelector('[data-h-modebtn="standard"]').getAttribute("aria-pressed"), "true");
    sheet.querySelector('[data-h="done"]').click();
    await save(section);
    const saved = savedHardKey(getServer);
    assert.equal(saved.ButtonAction.CommandName, "1");
    assert.equal(saved.ButtonLongPressAction, null);
  });

  it("Custom Hold, then a sequence press, keeps Custom Hold until a hold is picked (#828)", async () => {
    const config = configWithHardKey();
    config.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16417Activity100").Sequences = [{
      Name: "Up twice", SequenceId: 4001,
      Actions: [{ __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "VolumeUp", "FunctionId-": 0, Order: 0, EventType: 0, Id: 0 }],
    }];
    const { section, sheet, getServer } = await openHardKey(config);
    sheet.querySelector('[data-h-modebtn="custom"]').click();
    sheet.querySelector('[data-h-dev="__sequences__"]').click();
    sheet.querySelectorAll("[data-h-seq]")[0].click();
    assertWaitingForHold(sheet);
    holdRow(sheet, "Home").click();
    sheet.querySelector('[data-h="done"]').click();
    await save(section);
    const saved = savedHardKey(getServer);
    assert.equal(saved.ButtonAction.__type, "ButtonSequenceAction");
    assert.equal(saved.ButtonLongPressAction.CommandName, "Home");
    assert.equal(saved.ButtonLongPressAction.EventType, 2);
  });

  it("on-screen button: Custom Hold, then another press, keeps Custom Hold until a hold is picked (#828)", async () => {
    const hub = await import("../public/js/state.js");
    const { createTouchScreenView } = await import("../public/js/views/touch-screen.js");
    const { getServer } = wireHubFetch(makeConfig(), hub);
    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    await createTouchScreenView(section).onShow({ args: ["100"] });
    section.querySelector('[data-act="add"]').click();
    const sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.trim() === "1").click();
    sheet.querySelector('[data-mode="custom"]').click();
    sheet.querySelectorAll("[data-pick-command]").find((r) => r.textContent.includes("VolumeUp")).click();
    assert.equal(sheet.querySelector('[data-mode="custom"]').getAttribute("aria-pressed"), "true");
    assert.notEqual(sheet.querySelector("[data-pick-long]").style.display, "none");
    assert.equal(sheet.querySelector('[data-sheet="done"]').disabled, true);
    sheet.querySelectorAll("[data-long-command]").find((r) => r.getAttribute("data-long-command") === "Home").click();
    sheet.querySelector('[data-sheet="done"]').click();
    section.querySelector('[data-act="save"]').click();
    await new Promise((resolve) => setTimeout(resolve, 10));
    const touch = getServer().mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16417Activity100");
    const added = touch.Buttons.find((b) => b.__type === "SoftRemoteButton" && b.ButtonAction?.CommandName === "VolumeUp");
    assert.ok(added);
    assert.equal(added.ButtonLongPressAction.CommandName, "Home");
    assert.equal(added.ButtonLongPressAction.EventType, 2);
  });
});

/* Discussion #584, kept in this file for its DOM harness: a start or end step
   can use any device on the hub, not only the activity's own. The stock engine
   looks a step's device up in the hub's whole device list and never powers it
   (proven on the real engine, see the pull request). */
describe("Discussion #584: a start or end step can use a device outside the activity", () => {
  let env;
  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  const LAMP_STEP = { __type: "CommandActivityAction", ActionOrder: 0, "DeviceId-": 20, CommandName: "Toggle", Duration: null };

  // Watch TV uses the LG TV only; the Lamp is on the hub and in no activity.
  function configWithLamp() {
    const config = makeConfig();
    config.deviceList.DevicesWithFeatures.push({
      Device: { "Id-": 20, Name: "Lamp", Transport: 64 },
      Commands: [{ Name: "PowerOn", "FunctionId-": 0 }, { Name: "Toggle", "FunctionId-": 0 }],
    });
    return config;
  }

  async function openWizardSteps() {
    const { createWizardView } = await import("../public/js/views/wizard.js");
    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    await createWizardView(section).onShow({ args: ["100"] });
    section.querySelector('[data-go="2"]').click();
    return section;
  }

  async function saveWizard(section) {
    section.querySelector('[data-go="4"]').click();
    section.querySelector('[data-act="next"]').click();
    await new Promise((r) => setTimeout(r, 10));
  }

  it("the wizard's step picker offers it under Other devices, saves the step without adding a role, and shows it again", async () => {
    const hub = await import("../public/js/state.js");
    const { getServer } = wireHubFetch(configWithLamp(), hub);

    let section = await openWizardSteps();
    assert.match(section.textContent, /A device used only in a step isn't turned on or off by this activity\./);
    section.querySelector('[data-step-add="leave"]').click();
    const sheet = env.doc.querySelector("dialog.pick-sheet .sheet-content");
    assert.deepEqual(
      sheet.querySelector("[data-step-pick-chips]").children.map((c) => c.textContent.trim()),
      ["LG TV", "Other devices", "Lamp"],
      "the activity's own device first, then the rest under a plain heading",
    );
    sheet.querySelectorAll("[data-step-pick-device]").find((c) => c.textContent.trim() === "Lamp").click();
    const rows = sheet.querySelectorAll("[data-step-pick-command]");
    assert.deepEqual(rows.map((r) => r.textContent.trim()), ["Toggle"], "power commands stay out of the list");
    rows[0].click();
    assert.equal(env.doc.querySelector("dialog.pick-sheet"), null);
    assert.match(section.textContent, /Lamp · Toggle/);

    await saveWizard(section);
    let saved = getServer().activityList.Activities[0];
    assert.deepEqual(saved.LeaveActions, [LAMP_STEP]);
    assert.deepEqual(saved.EnterActions, []);
    assert.deepEqual(saved.Roles.map((r) => r["DeviceId-"]), [10, 10], "the step adds no role");

    // Reopened: named, movable, removable, and unchanged by a second save.
    section = await openWizardSteps();
    assert.match(section.textContent, /Lamp · Toggle/);
    assert.doesNotMatch(section.textContent, /Missing device/);
    section.querySelector('[data-step-add-wait="leave"]').click();
    section.querySelector('[data-step-up="leave"][data-step-index="1"]').click();
    assert.match(section.querySelectorAll(".wiz-step")[1].textContent, /Lamp · Toggle/, "moved below the wait");
    section.querySelector('[data-step-remove="leave"][data-step-index="0"]').click();
    await saveWizard(section);
    saved = getServer().activityList.Activities[0];
    assert.deepEqual(saved.LeaveActions, [LAMP_STEP]);
    assert.deepEqual(saved.Roles.map((r) => r["DeviceId-"]), [10, 10]);

    // The hub's own writer accepts it (codexactivity validateGraph).
    const probe = spawnSync("luajit", ["-v"]);
    if (!probe.error && probe.status === 0) {
      const dir = mkdtempSync(join(tmpdir(), "d584-lua-"));
      try {
        const server = getServer();
        const cases = [{
          name: "step-device-outside-activity",
          oldMapList: configWithLamp().mapList,
          graph: { activityList: server.activityList, mapList: server.mapList, functionList: server.functionList, deviceList: server.deviceList },
        }];
        const p = join(dir, "cases.json");
        writeFileSync(p, JSON.stringify(cases));
        const out = execFileSync("luajit", ["tools/touch-validator/codexactivity-contract-run.lua", p], { encoding: "utf8" });
        assert.match(out, /step-device-outside-activity\tok/);
      } finally {
        rmSync(dir, { recursive: true, force: true });
      }
    }
  });

  it("the advanced editor lists the step with the device's name and raises nothing about it", async () => {
    const hub = await import("../public/js/state.js");
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const plain = configWithLamp();
    const config = configWithLamp();
    config.activityList.Activities[0].LeaveActions = [LAMP_STEP];

    const issuesOf = async (seed) => {
      wireHubFetch(seed, hub);
      const section = env.doc.createElement("section");
      env.doc.body.querySelector("#main").appendChild(section);
      await createAdvancedEditorView(section).onShow({ args: ["100"] });
      return { section, issues: section.querySelectorAll(".ae-issue").map((i) => i.textContent.trim()) };
    };
    const before = await issuesOf(plain);
    const { section, issues } = await issuesOf(config);
    assert.match(section.querySelectorAll(".ae-steps")[1].textContent, /Lamp: Toggle/);
    assert.deepEqual(issues, before.issues, "the step adds no warning and no error");
  });
});

/* Kept in this file for its DOM harness: a start or end step's
   delay is stored in seconds (the engine multiplies it by 1000), and the
   advanced editor labelled it "ms". A command's hold is in ms and stays. */
describe("the advanced editor shows a step's delay in seconds", () => {
  let env;
  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  it("a 2-second and a 1.5-second delay read as the guided editor shows them", async () => {
    const hub = await import("../public/js/state.js");
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const config = makeConfig();
    config.activityList.Activities[0].EnterActions = [
      { __type: "DelayActivityAction", ActionOrder: 0, Duration: 2 },
      { __type: "CommandActivityAction", ActionOrder: 1, "DeviceId-": 10, CommandName: "VolumeUp", Duration: 1500 },
      { __type: "DelayActivityAction", ActionOrder: 2, Duration: 1.5 },
    ];
    wireHubFetch(config, hub);

    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    await createAdvancedEditorView(section).onShow({ args: ["100"] });

    const steps = section.querySelectorAll(".ae-steps")[0];
    assert.deepEqual(
      steps.querySelectorAll("li").map((li) => li.textContent),
      ["Wait 2 s", "LG TV: VolumeUp (held 1500 ms)", "Wait 1.5 s"],
    );
  });
});

describe("advanced editor activity menu navigation", () => {
  let env;
  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  it("opens the clicked activity and preserves bare-route fallback behavior", async () => {
    const hub = await import("../public/js/state.js");
    const { createActivitiesHomeView } = await import("../public/js/views/activities-home.js");
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const config = makeConfig();
    const second = structuredClone(config.activityList.Activities[0]);
    second["Id-"] = 200;
    second.Name = second.ActivityDisplayName = "Dune HD";
    second.ActivityOrder = 1;
    second.IsTuningDefault = false;
    config.activityList.Activities.push(second);
    wireHubFetch(config, hub);
    hub.state.currentId = "-1";

    const editorSection = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(editorSection);
    const editor = createAdvancedEditorView(editorSection);
    location.hash = "#editor";
    await editor.onShow();
    assert.equal(editorSection.querySelector("[data-title]")?.textContent, "Watch TV");

    const activitiesSection = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(activitiesSection);
    createActivitiesHomeView(activitiesSection).onShow();
    const menuButton = activitiesSection.querySelector('[data-menu-for="200"]');
    menuButton.getBoundingClientRect = () => ({ right: 100, bottom: 100, top: 80 });
    env.doc.documentElement.clientWidth = 800;
    globalThis.window.innerHeight = 600;
    menuButton.click();
    env.doc.querySelector('[data-menu-item="editor"]').click();

    const args = location.hash.replace(/^#/, "").split("/").slice(1).filter(Boolean);
    await editor.onShow({ args });
    assert.deepEqual(
      { hash: location.hash, activity: editorSection.querySelector("[data-title]")?.textContent },
      { hash: "#editor/200", activity: "Dune HD" },
    );

    await editor.onShow();
    assert.equal(editorSection.querySelector("[data-title]")?.textContent, "Dune HD");
    await editor.onShow({ args: ["missing"] });
    assert.equal(editorSection.querySelector("[data-title]")?.textContent, "Dune HD");
  });

  it("gives the running activity the same menu and opens that activity", async () => {
    const hub = await import("../public/js/state.js");
    const { createActivitiesHomeView } = await import("../public/js/views/activities-home.js");
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const config = makeConfig();
    const second = structuredClone(config.activityList.Activities[0]);
    second["Id-"] = 200;
    second.Name = second.ActivityDisplayName = "Dune HD";
    second.ActivityOrder = 1;
    second.IsTuningDefault = false;
    config.activityList.Activities.push(second);
    wireHubFetch(config, hub);
    hub.state.currentId = "100";

    const activitiesSection = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(activitiesSection);
    createActivitiesHomeView(activitiesSection).onShow();
    env.doc.documentElement.clientWidth = 800;
    globalThis.window.innerHeight = 600;
    const openActivityMenu = (id) => {
      const button = activitiesSection.querySelector(`[data-menu-for="${id}"]`);
      assert.ok(button, `activity ${id} has a menu button`);
      button.getBoundingClientRect = () => ({ right: 100, bottom: 100, top: 80 });
      button.click();
      return env.doc.querySelector("dialog.m-menu");
    };
    const itemIds = (menu) => menu.querySelectorAll("[data-menu-item]").map((item) => item.dataset.menuItem);

    const otherMenu = openActivityMenu("200");
    const expected = itemIds(otherMenu);
    otherMenu.close();

    const runningMenu = openActivityMenu("100");
    assert.deepEqual(itemIds(runningMenu), expected);
    runningMenu.querySelector('[data-menu-item="editor"]').click();
    assert.equal(location.hash, "#editor/100");

    const editorSection = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(editorSection);
    await createAdvancedEditorView(editorSection).onShow({ args: ["100"] });
    assert.equal(editorSection.querySelector("[data-title]")?.textContent, "Watch TV");
  });

  it("disables Delete on the running activity with stop-first wording while keeping Delete usable on non-running activities", async () => {
    const hub = await import("../public/js/state.js");
    const { createActivitiesHomeView } = await import("../public/js/views/activities-home.js");
    const config = makeConfig();
    const second = structuredClone(config.activityList.Activities[0]);
    second["Id-"] = 200;
    second.Name = second.ActivityDisplayName = "Dune HD";
    second.ActivityOrder = 1;
    second.IsTuningDefault = false;
    config.activityList.Activities.push(second);
    const { getServer, saves } = wireHubFetch(config, hub);
    hub.state.currentId = "100";

    const activitiesSection = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(activitiesSection);
    createActivitiesHomeView(activitiesSection).onShow();
    env.doc.documentElement.clientWidth = 800;
    globalThis.window.innerHeight = 600;
    const openActivityMenu = (id) => {
      const button = activitiesSection.querySelector(`[data-menu-for="${id}"]`);
      assert.ok(button, `activity ${id} has a menu button`);
      button.getBoundingClientRect = () => ({ right: 100, bottom: 100, top: 80 });
      button.click();
      return env.doc.querySelector("dialog.m-menu");
    };

    const runningMenu = openActivityMenu("100");
    const runningDelete = runningMenu.querySelector('[data-menu-item="delete"]');
    assert.ok(runningDelete, "running activity menu keeps the delete item");
    assert.equal(runningDelete.disabled, true, "running activity Delete must be disabled");
    assert.equal(runningDelete.hasAttribute("disabled"), true);
    assert.equal(runningDelete.textContent.trim(), "Delete (stop it first)");
    runningDelete.click();
    assert.equal(env.doc.querySelector("dialog.m-dialog"), null, "clicking disabled Delete must not open confirm dialog");
    assert.equal(saves.length, 0);
    runningMenu.close();

    const otherMenu = openActivityMenu("200");
    const otherDelete = otherMenu.querySelector('[data-menu-item="delete"]');
    assert.ok(otherDelete, "non-running activity menu keeps the delete item");
    assert.equal(otherDelete.disabled, false, "non-running activity Delete stays enabled");
    assert.equal(otherDelete.hasAttribute("disabled"), false);
    assert.equal(otherDelete.textContent.trim(), "Delete");
    otherDelete.click();
    const confirm = env.doc.querySelector("dialog.m-dialog");
    assert.ok(confirm, "non-running Delete opens confirmation dialog");
    confirm.querySelector('[data-answer="yes"]').click();
    await new Promise((r) => setTimeout(r, 20));
    assert.equal(saves.length, 1);
    assert.deepEqual(
      getServer().activityList.Activities.map((a) => a["Id-"]),
      [100],
    );
  });
});

describe("activities reorder draft", () => {
  let env;
  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  function threeActivityConfig() {
    const config = makeConfig();
    const second = structuredClone(config.activityList.Activities[0]);
    second["Id-"] = 200;
    second.Name = second.ActivityDisplayName = "Dune HD";
    second.ActivityOrder = 1;
    second.IsTuningDefault = false;
    const third = structuredClone(config.activityList.Activities[0]);
    third["Id-"] = 300;
    third.Name = third.ActivityDisplayName = "Radio";
    third.ActivityOrder = 2;
    third.IsTuningDefault = false;
    config.activityList.Activities.push(second, third);
    return config;
  }

  async function openView(config) {
    const hub = await import("../public/js/state.js");
    const { createActivitiesHomeView } = await import("../public/js/views/activities-home.js");
    const wired = wireHubFetch(config, hub);
    hub.state.currentId = "-1";
    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    const view = createActivitiesHomeView(section);
    view.onShow();
    env.doc.documentElement.clientWidth = 800;
    globalThis.window.innerHeight = 600;
    return { hub, section, view, ...wired };
  }

  function choose(section, id, choice) {
    const button = section.querySelector(`[data-menu-for="${id}"]`);
    assert.ok(button, `activity ${id} has a menu button`);
    button.getBoundingClientRect = () => ({ right: 100, bottom: 100, top: 80 });
    button.click();
    const item = env.doc.querySelector(`[data-menu-item="${choice}"]`);
    assert.ok(item, `menu offers ${choice}`);
    item.click();
  }

  const rowNames = (section) => section.querySelectorAll(".act-row-name").map((n) => n.textContent.trim());
  const tick = () => new Promise((r) => setTimeout(r, 20));

  it("three moves in a row send no request", async () => {
    const { section, saves, getServer } = await openView(threeActivityConfig());
    choose(section, "300", "up");
    choose(section, "300", "up");
    choose(section, "100", "down");
    assert.equal(saves.length, 0);
    assert.deepEqual(getServer().activityList.Activities.map((a) => a["Id-"]), [100, 200, 300]);
    assert.deepEqual(rowNames(section), ["Radio", "Dune HD", "Watch TV"]);
    assert.ok(section.querySelector('[data-act="apply-order"]'), "Apply is offered");
    assert.ok(section.querySelector('[data-act="discard-order"]'), "Discard is offered");
  });

  it("Apply sends one ActivityList-only save with the final order", async () => {
    const { section, saves, getServer } = await openView(threeActivityConfig());
    choose(section, "300", "up");
    choose(section, "300", "up");
    choose(section, "100", "down");
    section.querySelector('[data-act="apply-order"]').click();
    await tick();
    assert.equal(saves.length, 1);
    assert.ok(saves[0].activityList, "save carries activityList");
    assert.equal("mapList" in saves[0], false, "save omits mapList");
    assert.equal("functionList" in saves[0], false, "save omits functionList");
    assert.deepEqual(
      saves[0].activityList.Activities.map((a) => [a["Id-"], a.ActivityOrder]),
      [[300, 0], [200, 1], [100, 2]],
    );
    assert.deepEqual(
      getServer().activityList.Activities.map((a) => a["Id-"]),
      [300, 200, 100],
    );
    assert.equal(section.querySelector('[data-act="apply-order"]'), null, "Apply is gone after saving");
  });

  it("Discard restores the hub's order", async () => {
    const { section, saves } = await openView(threeActivityConfig());
    choose(section, "300", "up");
    assert.deepEqual(rowNames(section), ["Watch TV", "Radio", "Dune HD"]);
    section.querySelector('[data-act="discard-order"]').click();
    assert.equal(saves.length, 0);
    assert.deepEqual(rowNames(section), ["Watch TV", "Dune HD", "Radio"]);
    assert.equal(section.querySelector('[data-act="apply-order"]'), null, "Apply is gone after Discard");
  });

  it("a failed Apply keeps the local order and reports, so Apply can be retried", async () => {
    const { section, saves } = await openView(threeActivityConfig());
    choose(section, "300", "up");
    const realFetch = globalThis.fetch;
    globalThis.fetch = async (url, init) => (String(url).includes("/api/activity-save")
      ? { ok: false, status: 500, headers: { get: () => null }, text: async () => JSON.stringify({ error: "boom" }), json: async () => ({ error: "boom" }) }
      : realFetch(url, init));
    section.querySelector('[data-act="apply-order"]').click();
    await tick();
    globalThis.fetch = realFetch;
    assert.equal(saves.length, 0);
    assert.deepEqual(rowNames(section), ["Watch TV", "Radio", "Dune HD"]);
    assert.match(env.doc.querySelector("#snackbars").textContent, /Couldn't save the new order/);
    assert.ok(section.querySelector('[data-act="apply-order"]'), "Apply stays for a retry");
    section.querySelector('[data-act="apply-order"]').click();
    await tick();
    assert.equal(saves.length, 1);
  });
});
