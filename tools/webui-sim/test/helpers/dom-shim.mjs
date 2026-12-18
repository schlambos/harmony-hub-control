/* Minimal DOM + HTML parser so the real view modules run in Node.
   createDomEnv() builds a fresh set of classes on every call, so no state is
   shared between tests or files. install() puts a new document on globalThis
   and returns { doc, restore }. */

export function createDomEnv() {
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

  class DomDocument {
    constructor() {
      this.activeElement = null;
      this.head = null;
      this.listeners = new Map();
      this.createElement = (tag) => new DomElement(tag, this);
      this.documentElement = new DomElement("html", this);
      this.head = new DomElement("head", this);
      this.body = new DomElement("body", this);
      this.documentElement.appendChild(this.head);
      this.documentElement.appendChild(this.body);
      this.body.innerHTML = `<div id="appBar"></div><div id="snackbars"></div><main id="main"></main>`;
    }
    addEventListener(ev, fn) { if (!this.listeners.has(ev)) this.listeners.set(ev, []); this.listeners.get(ev).push(fn); }
    dispatchEvent(event) { for (const fn of this.listeners.get(event.type) ?? []) fn(event); }
    getElementById(id) { return this.body.querySelector(`#${id}`); }
    querySelector(s) { return this.body.querySelector(s); }
    querySelectorAll(s) { return this.body.querySelectorAll(s); }
  }

  function install() {
    const doc = new DomDocument();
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

  return { DomElement, DomDocument, selectorMatch, decodeEntities, install };
}
