// Regression tests for Item 2 (Sprint 5): IsTuningDefault UI controls on
// Favorites (#favorites/<id>) and Advanced Editor Setup tab (#advanced-editor),
// pre-save warning notice, clearing sibling defaults on the same device while
// keeping other tuning devices' defaults, and updating the Favorites hint.
import { describe, it, beforeEach, afterEach } from "node:test";
import assert from "node:assert/strict";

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

function makeSeed() {
  const surface = { "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001 };
  const amap = (activity, mapId) => ({
    __type: "ActivityButtonMap", "ButtonMapId-": mapId, "ActivityId-": activity,
    ButtonMapIdentifier: `16414Activity${activity}`, ...surface, Sequences: [],
    Buttons: [{
      __type: "HardRemoteButton", ButtonId: 2000 + activity, ButtonKey: "VolumeUp", ButtonState: 1, FunctionGroupType: 0,
      ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "VolumeUp", "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 },
      ButtonLongPressAction: null, ButtonDoublePressAction: null,
    }],
  });
  return {
    ok: true,
    revision: "rev1",
    activityList: {
      Activities: [
        {
          "Id-": 101, Name: "Watch Cable", ActivityDisplayName: "Watch Cable", ActivityOrder: 0, Type: 1, ActivityGroup: 1,
          IsTuningDefault: true, EnterActions: [], LeaveActions: [],
          Roles: [
            { __type: "DisplayActivityRole", "DeviceId-": 10, "Id-": 9001, PowerOnOrder: 0, PowerOffOrder: 0, SelectedInput: null, NextDevicePowerOnDelay: null },
            { __type: "ChannelChangingActivityRole", "DeviceId-": 20, "Id-": 9002, PowerOnOrder: 1, PowerOffOrder: 1, SelectedInput: null, NextDevicePowerOnDelay: null },
          ],
        },
        {
          "Id-": 102, Name: "Guest Cable", ActivityDisplayName: "Guest Cable", ActivityOrder: 1, Type: 1, ActivityGroup: 1,
          IsTuningDefault: false, EnterActions: [], LeaveActions: [],
          Roles: [
            { __type: "DisplayActivityRole", "DeviceId-": 10, "Id-": 9003, PowerOnOrder: 0, PowerOffOrder: 0, SelectedInput: null, NextDevicePowerOnDelay: null },
            { __type: "ChannelChangingActivityRole", "DeviceId-": 20, "Id-": 9004, PowerOnOrder: 1, PowerOffOrder: 1, SelectedInput: null, NextDevicePowerOnDelay: null },
          ],
        },
        {
          "Id-": 103, Name: "Watch Roku", ActivityDisplayName: "Watch Roku", ActivityOrder: 2, Type: 1, ActivityGroup: 1,
          IsTuningDefault: true, EnterActions: [], LeaveActions: [],
          Roles: [
            { __type: "ControlsRokuActivityRole", "DeviceId-": 30, "Id-": 9005, PowerOnOrder: 0, PowerOffOrder: 0, SelectedInput: null, NextDevicePowerOnDelay: null },
          ],
        },
      ],
    },
    mapList: {
      ButtonMaps: [
        amap(101, 5101),
        amap(102, 5102),
        amap(103, 5103),
        { __type: "RootButtonMap", "ButtonMapId-": 5000, ButtonMapIdentifier: "16414Root", ...surface, Buttons: [] },
      ],
    },
    functionList: {
      FunctionMaps: [
        { __type: "ActivityFunctionMap", "ActivityId-": 101, UIModeName: "Functions.UserConfigurator.101", FunctionGroups: [] },
        { __type: "ActivityFunctionMap", "ActivityId-": 102, UIModeName: "Functions.UserConfigurator.102", FunctionGroups: [] },
        { __type: "ActivityFunctionMap", "ActivityId-": 103, UIModeName: "Functions.UserConfigurator.103", FunctionGroups: [] },
      ],
    },
    deviceList: {
      DevicesWithFeatures: [
        { Device: { "Id-": 10, Name: "LG TV", Transport: 1 }, Commands: [{ Name: "VolumeUp", "FunctionId-": 0 }] },
        { Device: { "Id-": 20, Name: "Cable box", Transport: 1 }, Commands: [{ Name: "1", "FunctionId-": 0 }] },
        { Device: { "Id-": 30, Name: "Roku", Transport: 4 }, Commands: [{ Name: "Home", "FunctionId-": 0 }] },
      ],
    },
  };
}

function wireFetch(seed, hub) {
  let server = structuredClone(seed);
  const saves = [];
  const favSaves = [];
  let favReply = {
    ok: true, exists: true, canCreate: true, actionTiles: true, etag: "\"f1\"", max: 64,
    positions: [{ number: "2", name: "News", station: "s1" }],
  };
  globalThis.fetch = async (url, init = {}) => {
    const u = new URL(String(url), "http://hub.local");
    const reply = (status, body) => ({
      ok: status >= 200 && status < 300, status,
      text: async () => JSON.stringify(body), json: async () => body,
    });
    if (u.pathname === "/api/activity-config") return reply(200, { ...server, ok: true });
    if (u.pathname === "/api/remotes") return reply(200, { ok: true, remotes: [{ equadId: "16414" }] });
    if (u.pathname === "/api/activity-save") {
      const body = JSON.parse(init.body);
      saves.push(body);
      server = { ...server, activityList: body.activityList, mapList: body.mapList, functionList: body.functionList, revision: `rev${saves.length + 1}` };
      return reply(200, { ok: true, revision: server.revision });
    }
    if (u.pathname === "/api/favorites" && (!init.method || init.method === "GET")) return reply(200, favReply);
    if (u.pathname === "/api/favorites" && init.method === "POST") {
      const body = JSON.parse(init.body);
      favSaves.push(body);
      favReply = { ...favReply, etag: `"f${favSaves.length + 1}"`, positions: body.positions };
      return reply(200, favReply);
    }
    return reply(404, { ok: false });
  };
  hub.state.config = structuredClone(server);
  hub.state.configLoaded = true;
  hub.state.configError = null;
  return { getServer: () => server, saves, favSaves };
}

describe("Item 2: IsTuningDefault control, warning, save payload, and hint update", () => {
  let env;
  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  it("Favorites screen warns before save, clears same device's other default, preserves other device's default, and updates hint on Save (even alongside list edits)", async () => {
    const hub = await import("../public/js/state.js");
    const { createFavoritesView } = await import("../public/js/views/favorites.js");
    const { getServer, saves, favSaves } = wireFetch(makeSeed(), hub);

    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    const view = createFavoritesView(section);
    await view.onShow({ args: ["102"] });

    assert.match(section.textContent, /The remote won't show these favorites in “Guest Cable” because it isn't the default activity for Cable box\./);
    const sw = section.querySelector("[data-tuning-default]");
    assert.ok(sw);
    assert.equal(sw.checked, false);
    assert.equal(section.querySelector("[data-tuning-notice]"), null);

    // Also move/delete so BOTH listDirty() and tuningDirty() are true at Save.
    section.querySelector('[data-delete]').click();
    const toggleBefore = section.querySelector("[data-tuning-default]");
    toggleBefore.checked = true;
    toggleBefore.dispatchEvent({ type: "change", target: toggleBefore });

    const notice = section.querySelector("[data-tuning-notice]");
    assert.ok(notice, "warning must appear before Save");
    assert.match(notice.textContent, /Saving turns this off on “Watch Cable”, so Cable box shows its favourites here instead\./);

    section.querySelector('[data-act="save"]').click();
    await new Promise((r) => setTimeout(r, 30));

    assert.equal(favSaves.length, 1);
    assert.equal(saves.length, 1);
    const acts = getServer().activityList.Activities;
    assert.equal(acts.find((a) => a["Id-"] === 102).IsTuningDefault, true);
    assert.equal(acts.find((a) => a["Id-"] === 101).IsTuningDefault, false, "same tuning device cleared");
    assert.equal(acts.find((a) => a["Id-"] === 103).IsTuningDefault, true, "other tuning device keeps its default");
    assert.match(section.textContent, /The remote shows these favorites in this activity because it is the default activity for Cable box\./);
    assert.doesNotMatch(section.textContent, /won't show these favorites/);
    assert.equal(section.querySelector("[data-tuning-notice]"), null, "conflict notice clears once saved");
  });

  it("Advanced Editor Setup tab offers the switch, warns before Save, and clears sibling defaults on Save", async () => {
    const hub = await import("../public/js/state.js");
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const { getServer, saves } = wireFetch(makeSeed(), hub);

    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    const view = createAdvancedEditorView(section);
    await view.onShow();
    // Pick Guest Cable (102), which shares Cable box with Watch Cable (101).
    section.querySelector('[data-select="102"]').click();
    await new Promise((r) => setTimeout(r, 15));

    const sw = section.querySelector('[data-field="tuningDefault"]');
    assert.ok(sw);
    assert.equal(sw.checked, false);
    assert.equal(section.querySelector("[data-tuning-notice]"), null);

    sw.checked = true;
    sw.dispatchEvent({ type: "change", target: sw });

    const notice = section.querySelector("[data-tuning-notice]");
    assert.ok(notice);
    assert.match(notice.textContent, /Saving turns this off on “Watch Cable”, so Cable box shows its favourites here instead\./);

    section.querySelector('[data-act="save"]').click();
    await new Promise((r) => setTimeout(r, 30));

    assert.equal(saves.length, 1);
    const acts = getServer().activityList.Activities;
    assert.equal(acts.find((a) => a["Id-"] === 102).IsTuningDefault, true);
    assert.equal(acts.find((a) => a["Id-"] === 101).IsTuningDefault, false);
    assert.equal(acts.find((a) => a["Id-"] === 103).IsTuningDefault, true);
  });
});
