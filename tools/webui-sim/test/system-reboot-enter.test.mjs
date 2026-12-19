// The System page's Reboot hub guard on a fake DOM: Enter after typing the
// exact word confirms like the button does, wrong text never sends, Escape
// still cancels, and the accepted state is shown.
import { describe, it, beforeEach, afterEach } from "node:test";
import assert from "node:assert/strict";

class FakeClassList {
  constructor() { this.set = new Set(); }
  add(...names) { for (const n of names) for (const p of String(n).split(/\s+/)) if (p) this.set.add(p); }
  remove(...names) { for (const n of names) this.set.delete(n); }
  contains(name) { return this.set.has(name); }
  toString() { return [...this.set].join(" "); }
}

class FakeElement {
  constructor(tag) {
    this.tagName = String(tag).toUpperCase();
    this.children = [];
    this.attributes = new Map();
    this.listeners = new Map();
    this.classList = new FakeClassList();
    this.parentNode = null;
    this._text = "";
    this.value = "";
  }
  set className(v) { this.classList = new FakeClassList(); this.classList.add(v); }
  get className() { return this.classList.toString(); }
  set textContent(v) { this._text = String(v ?? ""); this.children = []; }
  get textContent() {
    return this.children.length ? this.children.map((c) => c.textContent).join("") : this._text;
  }
  setAttribute(k, v) { this.attributes.set(k, String(v)); }
  getAttribute(k) { return this.attributes.get(k) ?? null; }
  removeAttribute(k) { this.attributes.delete(k); }
  appendChild(child) { child.parentNode = this; this.children.push(child); return child; }
  replaceChildren(...nodes) { this.children = []; this._text = ""; for (const n of nodes) this.appendChild(n); }
  after(node) {
    const siblings = this.parentNode.children;
    node.parentNode = this.parentNode;
    siblings.splice(siblings.indexOf(this) + 1, 0, node);
  }
  remove() {
    if (!this.parentNode) return;
    const siblings = this.parentNode.children;
    siblings.splice(siblings.indexOf(this), 1);
    this.parentNode = null;
  }
  focus() {}
  addEventListener(ev, fn) {
    if (!this.listeners.has(ev)) this.listeners.set(ev, []);
    this.listeners.get(ev).push(fn);
  }
  click() { for (const fn of this.listeners.get("click") ?? []) fn({ preventDefault() {} }); }
  key(key) { for (const fn of this.listeners.get("keydown") ?? []) fn({ key, preventDefault() {} }); }
  all(pred) {
    const out = [];
    const walk = (node) => node.children.forEach((c) => { if (pred(c)) out.push(c); walk(c); });
    walk(this);
    return out;
  }
  buttonNamed(text) { return this.all((n) => n.tagName === "BUTTON" && n.textContent === text)[0] ?? null; }
}

const origDocument = globalThis.document;
const origFetch = globalThis.fetch;
let posts;

beforeEach(() => {
  posts = [];
  globalThis.document = { createElement: (tag) => new FakeElement(tag) };
  globalThis.fetch = async (url, options = {}) => {
    posts.push({ url: String(url), body: options.body });
    return { ok: true, status: 200, text: async () => "<div class='msg'>Rebooting now.</div>" };
  };
});

afterEach(() => {
  globalThis.document = origDocument;
  globalThis.fetch = origFetch;
});

const flush = async () => { for (let i = 0; i < 10; i++) await new Promise((r) => setImmediate(r)); };
const { createSystemView } = await import("../public/js/views/system.js");

function openGuard() {
  const section = new FakeElement("section");
  createSystemView(section);
  const reboot = section.buttonNamed("Reboot hub");
  reboot.click();
  const input = section.all((n) => n.classList.contains("danger-guard-input"))[0];
  return { section, reboot, input };
}

const rebootPosts = () => posts.filter((p) => p.url === "/system" && p.body === "action=reboot");

describe("System page Reboot hub guard", () => {
  it("sends the reboot when Enter is pressed after typing REBOOT", async () => {
    const { section, input } = openGuard();
    input.value = "REBOOT";
    input.key("Enter");
    await flush();
    assert.equal(rebootPosts().length, 1);
    assert.match(section.textContent, /Rebooting now\. The hub will not answer until it finishes booting\./);
  });

  it("sends nothing when Enter is pressed with the wrong text", async () => {
    const { section, reboot, input } = openGuard();
    input.value = "reboot";
    input.key("Enter");
    await flush();
    assert.equal(posts.length, 0);
    assert.equal(reboot.textContent, "Confirm reboot");
    assert.ok(input.classList.contains("danger-guard-mismatch"));
    assert.doesNotMatch(section.textContent, /Rebooting now/);
  });

  it("sends nothing when Enter is pressed with an empty box", async () => {
    const { input } = openGuard();
    input.key("Enter");
    await flush();
    assert.equal(posts.length, 0);
  });

  it("still cancels on Escape", async () => {
    const { reboot, input } = openGuard();
    input.value = "REBOOT";
    input.key("Escape");
    await flush();
    assert.equal(posts.length, 0);
    assert.equal(reboot.textContent, "Reboot hub");
  });

  it("still sends once when Confirm reboot is clicked after typing REBOOT", async () => {
    const { reboot, input } = openGuard();
    input.value = "REBOOT";
    reboot.click();
    await flush();
    assert.equal(rebootPosts().length, 1);
  });

  it("does not send a second reboot on a repeated Enter", async () => {
    const { input } = openGuard();
    input.value = "REBOOT";
    input.key("Enter");
    input.key("Enter");
    await flush();
    assert.equal(rebootPosts().length, 1);
  });
});
