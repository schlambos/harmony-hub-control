// The model picked for a paired remote with a screen in Settings → Remotes,
// for when the skin in its radio record is missing or wrong: the real Remotes
// page and home control buttons editor on a small stand-in DOM, talking to the
// simulator. The hub's own handler and file are tested in
// tools/hal_remotes/test_webui_remote_override.c.
import { describe, it, before, after, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import { SCREEN_SKIN_IDS } from "../public/js/views/remotes-model.js";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 20000 + Math.floor(Math.random() * 200); // a range no other sim test uses
const BASE = `http://127.0.0.1:${PORT}`;
const realFetch = globalThis.fetch;
let proc;
let altered = {}; // by route: a change to make to the simulator's answer

/* Markup stays text (tests read it there); a part asked for by selector is made once per markup. */
class El {
  constructor() {
    Object.assign(this, { html: "", hidden: false, open: false, dataset: {}, parts: new Map(), on: {}, classList: { add() {}, remove() {}, toggle() {} } });
  }
  get innerHTML() { return this.html; }
  set innerHTML(html) { this.html = String(html); this.parts.clear(); }
  querySelector(selector) {
    if (!this.parts.has(selector)) this.parts.set(selector, new El());
    return this.parts.get(selector);
  }
  addEventListener(type, fn) { (this.on[type] ??= []).push(fn); }
  removeEventListener() {}
  fire(type, target) { for (const fn of this.on[type] ?? []) fn({ target }); }
  append() {}
  appendChild() {}
  replaceWith() {}
  remove() {}
  setAttribute() {}
  focus() {}
  contains() { return false; }
  // Every question the page asks here is answered yes.
  showModal() {
    this.open = true;
    queueMicrotask(() => this.fire("click", { closest: () => ({ dataset: { answer: "yes" } }) }));
  }
  close() { this.open = false; this.fire("close"); }
}

const snackbars = new El();
globalThis.document = { createElement: () => new El(), getElementById: (id) => (id === "snackbars" ? snackbars : null), addEventListener() {}, body: new El(), activeElement: null };
globalThis.window = { addEventListener() {} };
globalThis.CSS = { escape: String };
globalThis.fetch = async (path, options) => {
  const response = await realFetch(`${BASE}${path}`, options);
  return altered[path] ? new Response(JSON.stringify(altered[path](await response.json())), { status: response.status }) : response;
};
const { createRemotesView } = await import("../public/js/views/remotes.js");
const { createHomeButtonsView } = await import("../public/js/views/home-buttons.js");
const { createTouchScreenView } = await import("../public/js/views/touch-screen.js");
const hub = await import("../public/js/state.js");

const post = (path, body, headers = {}) => realFetch(`${BASE}${path}`, {
  method: "POST",
  headers: { "Content-Type": "application/json", ...headers },
  body: typeof body === "string" ? body : JSON.stringify(body),
});
const list = async () => (await realFetch(`${BASE}/api/remotes`)).json();

const SMART = { EquadID: "16414", DeviceIndex: "1", RFID: "1000000001" };
const COMPANION = { EquadID: "16422", DeviceIndex: "4", RFID: "1000000004" };
const screen = (SkinId, { DeviceIndex = "2", RFID = "2000000001" } = {}) => ({ EquadID: "16417", DeviceIndex, RFID, SkinId });
const radio = (...devices) => post("/api/sim/remotes", { devices });

async function until(ready, what) {
  for (let i = 0; i < 400; i++) {
    if (ready()) return;
    await new Promise((resolve) => setTimeout(resolve, 20));
  }
  assert.fail(`never saw: ${what}`);
}

/* The Remotes page, freshly opened, and what it shows. */
async function openRemotes() {
  const section = new El();
  const view = createRemotesView(section);
  const root = section.querySelector("#remotesRoot");
  const page = {
    view,
    root,
    html: () => root.innerHTML,
    rows: () => [...root.innerHTML.matchAll(/m-row-title">([^<]*)<\/span>\s*<span class="m-row-sub">([^<]*)<\/span>[\s\S]*?data-unpair="(\d)"/g)]
      .map(([, name, sub, slot]) => `${slot} ${name} | ${sub}`),
    settled: () => page.rows().length > 0 && !/<select data-model="[^>]* disabled/.test(root.innerHTML) && root.innerHTML.includes("Buttons for each activity"),
    async choose(rfid, value) {
      snackbars.innerHTML = "";
      root.fire("change", { matches: (selector) => selector === "select[data-model]", dataset: { model: rfid }, value: String(value) });
      await until(() => snackbars.innerHTML && page.settled(), "the model saved or refused");
    },
    async press(target) {
      root.fire("click", { closest: (selector) => (selector === `[data-${Object.keys(target)[0]}]` ? { dataset: target } : null) });
    },
  };
  view.onShow();
  await until(page.settled, "the paired remotes");
  return page;
}

/* A remote's Model list: its choices, and the chosen one. */
function choices(page, rfid) {
  const select = page.html().match(new RegExp(`<select data-model="${rfid}"[^>]*>([\\s\\S]*?)</select>`));
  if (!select) return null;
  const options = [...select[1].matchAll(/<option value="(\d+)"( selected)?>([^<]*)</g)].map(([, value, chosen, name]) => ({ value: Number(value), name, chosen: Boolean(chosen) }));
  return { options, chosen: options.filter((o) => o.chosen).map((o) => o.name) };
}

const homeCard = (page) => page.html().match(/Home control buttons<\/span><\/div>\s*<p class="list-note">([^<]*)</)?.[1] ?? null;

/* The home control buttons editor, freshly opened: its heading and button labels. */
async function openEditor() {
  const section = new El();
  await createHomeButtonsView(section).onShow({ args: ["screen"] });
  const html = section.querySelector("#homeButtonsRoot").innerHTML.replace(/<svg[\s\S]*?<\/svg>/g, "");
  return {
    title: html.match(/<h2 tabindex="-1">([^<]*)</)?.[1],
    labels: [...html.matchAll(/wiz-key-name">(?:<span class="wiz-key-icon"><\/span>)?([^<]*)</g)].map((m) => m[1]),
  };
}

const LIGHTS = ["Light 1", "Plug 1", "Light 2", "Plug 2", "+", "−"];
const DOTS = ["• 1 dot", "•• 2 dots", "••• 3 dots", "•••• 4 dots", "+", "−"];

before(async () => {
  proc = spawn(process.execPath, [SERVER], { env: { ...process.env, PORT: String(PORT) }, stdio: ["ignore", "pipe", "pipe"] });
  await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error("simulator didn't start")), 10000);
    proc.stdout.on("data", (chunk) => {
      if (String(chunk).includes("Listening")) {
        clearTimeout(timer);
        resolve();
      }
    });
    proc.on("exit", (code) => reject(new Error(`simulator exited (${code})`)));
  });
});
after(() => proc?.kill());
beforeEach(async () => {
  altered = {};
  await post("/api/sim/reset", {});
  await hub.reloadConfig();
});

describe("a remote whose model the hub doesn't know", () => {
  it("becomes a Harmony Elite everywhere once picked, and says it was set manually", async () => {
    await radio(SMART, screen(""));
    const page = await openRemotes();
    assert.deepEqual(page.rows(), ["1 Harmony Smart Control remote | Slot 1", "2 Harmony remote with a screen | Slot 2"]);
    assert.equal(homeCard(page), null);
    assert.deepEqual(choices(page, "2000000001").chosen, ["Automatic"]);
    assert.deepEqual(choices(page, "2000000001").options.map((o) => [o.value, o.name]), [
      [0, "Automatic"], [99, "Harmony Touch"], [100, "Harmony Ultimate"], [102, "Harmony Ultimate One"], [105, "Harmony Ultimate Home"],
      [108, "Harmony Ultimate Home (Pro)"], [111, "Harmony Elite"], [112, "Harmony 950"],
    ]);

    await page.choose("2000000001", 111);
    const elite = () => {
      assert.deepEqual(page.rows(), ["1 Harmony Smart Control remote | Slot 1", "2 Harmony Elite | Slot 2 · model set manually"]);
      assert.deepEqual(choices(page, "2000000001").chosen, ["Harmony Elite"]);
      assert.match(homeCard(page), /^Light 1, Plug 1, Light 2, Plug 2 and \+ \/ − on a Harmony Elite\./);
      assert.match(page.html(), /href="#homebuttons\/screen"/);
      assert.match(page.html(), /<h3 class="m-section">Harmony Elite<\/h3>/);
    };
    elite();
    assert.deepEqual(await openEditor(), { title: "Harmony Elite", labels: LIGHTS });
    // The radio's own answer is as it was.
    const answer = await list();
    assert.deepEqual(answer.modelOverrides, { 2000000001: "111" });
    assert.equal(JSON.parse(answer.reply).data.Devices[1].SkinId, "");

    // The radio record changes underneath: the pick stays, after Refresh and on a new page.
    await radio(SMART, screen("99"));
    await page.press({ act: "refresh" });
    await until(page.settled, "the refreshed list");
    elite();
    assert.deepEqual((await openRemotes()).rows(), page.rows());
    assert.deepEqual(await openEditor(), { title: "Harmony Elite", labels: LIGHTS });
  });

  it("goes back to the radio's latest skin at once when set to Automatic", async () => {
    await radio(screen(""));
    const page = await openRemotes();
    await page.choose("2000000001", 111);
    await radio(screen("112")); // corrected meanwhile, not read by the page yet
    await page.choose("2000000001", 0);
    assert.deepEqual(page.rows(), ["2 Harmony 950 | Slot 2"]);
    assert.deepEqual(choices(page, "2000000001").chosen, ["Automatic"]);
    assert.match(homeCard(page), /^• 1 dot, •• 2 dots, ••• 3 dots, •••• 4 dots and \+ \/ − on a Harmony 950\./);
    assert.deepEqual(await openEditor(), { title: "Harmony 950", labels: DOTS });

    await page.choose("2000000001", 111);
    await radio(screen("99"));
    await page.choose("2000000001", 0);
    assert.deepEqual(page.rows(), ["2 Harmony Touch | Slot 2"]);
    assert.equal(homeCard(page), null, "a Touch has no home control buttons");
  });

  it("shows the 950's dots once picked as one", async () => {
    await radio(screen("99"));
    const page = await openRemotes();
    await page.choose("2000000001", 112);
    assert.deepEqual(page.rows(), ["2 Harmony 950 | Slot 2 · model set manually"]);
    assert.match(homeCard(page), /^• 1 dot, •• 2 dots/);
    assert.deepEqual(await openEditor(), { title: "Harmony 950", labels: DOTS });
  });
});

describe("whose model it is", () => {
  it("two remotes with a screen each keep their own, and the 950's dots win when both are there", async () => {
    await radio(screen(""), screen("99", { DeviceIndex: "3", RFID: "3000000001" }));
    const page = await openRemotes();
    await page.choose("2000000001", 111);
    assert.deepEqual(page.rows(), [
      "2 Harmony Elite | Slot 2 · model set manually · same buttons as slot 3",
      "3 Harmony Touch | Slot 3 · same buttons as slot 2",
    ]);
    assert.deepEqual(choices(page, "3000000001").chosen, ["Automatic"]);
    assert.deepEqual((await openEditor()).labels, LIGHTS);
    await page.choose("3000000001", 112);
    assert.deepEqual(page.rows(), [
      "2 Harmony Elite | Slot 2 · model set manually · same buttons as slot 3",
      "3 Harmony 950 | Slot 3 · model set manually · same buttons as slot 2",
    ]);
    assert.match(homeCard(page), /^• 1 dot, •• 2 dots/);
    assert.deepEqual((await openEditor()).labels, DOTS);
  });

  it("a new remote in the same slot starts automatic, and a page still showing the old one changes nothing", async () => {
    await radio(screen(""));
    const page = await openRemotes();
    await page.choose("2000000001", 111);
    await radio(screen("99", { RFID: "2000000002" }));
    await page.choose("2000000001", 112);
    assert.match(snackbars.innerHTML.replaceAll("&#39;", "'"), /is-error.*The hub's radio doesn't list that remote now, so its model wasn't changed\./);
    assert.deepEqual(page.rows(), ["2 Harmony Touch | Slot 2"], "the list was read again");
    assert.deepEqual(choices(page, "2000000002").chosen, ["Automatic"]);
    assert.deepEqual((await list()).modelOverrides, { 2000000001: "111" });
  });

  it("keeps the name through pairing and unpairing another remote", async () => {
    await radio(COMPANION, screen(""));
    const page = await openRemotes();
    await page.choose("2000000001", 111);
    await page.press({ act: "pair" });
    await until(() => page.html().includes("<strong>Paired:</strong>") && page.settled(), "the pairing window's outcome");
    assert.match(page.html(), /Paired:<\/strong> Harmony Smart Control remote in slot 1\. Still paired: Harmony Elite in slot 2, Harmony Companion remote in slot 4\./);
    assert.equal(page.rows()[1], "2 Harmony Elite | Slot 2 · model set manually");
    await page.press({ unpair: "1" });
    await until(() => page.rows().length === 2 && page.settled(), "the Smart Control unpaired");
    assert.equal(page.rows()[0], "2 Harmony Elite | Slot 2 · model set manually");
  });

  it("only a remote with a screen has the control; the others' rows are as they were", async () => {
    await radio(SMART, screen(""), COMPANION);
    const page = await openRemotes();
    const others = () => page.html().match(/<div class="m-row">(?:(?!<div class="m-row">)[\s\S])*?data-unpair="[14]"[^>]*>Unpair<\/button>\s*<\/div>/g);
    const before = others();
    assert.equal(before.length, 2);
    assert.equal(page.html().match(/<select data-model=/g).length, 1);
    await page.choose("2000000001", 111);
    assert.deepEqual(others(), before);
  });

  it("is what the activity button editor calls it beside the other remotes", async () => {
    // Three kinds with keys: the Companion's maps are the Smart Control's, less one key.
    altered["/api/activity-config"] = (config) => {
      const maps = config.mapList.ButtonMaps;
      for (const map of maps.filter((m) => /^16414Activity/.test(m.ButtonMapIdentifier))) {
        maps.push({ ...map, ButtonMapIdentifier: map.ButtonMapIdentifier.replace("16414", "16422"), Buttons: map.Buttons.filter((b) => b.ButtonKey !== "VolumeUp") });
      }
      return config;
    };
    await radio(SMART, screen(""), COMPANION);
    await (await openRemotes()).choose("2000000001", 111);
    const section = new El();
    await createTouchScreenView(section).onShow({ args: ["48113644", COMPANION.EquadID] });
    const editor = section.querySelector("#touchRoot");
    await until(() => / · on the /.test(editor.innerHTML), "the other remotes' names");
    assert.match(editor.innerHTML, /VolumeUp · on the Elite · not on this remote/);
  });

  it("an older hub, which can't keep it, gets no control", async () => {
    altered["/api/remotes"] = ({ modelOverrides: _, ...reply }) => reply;
    await radio(screen(""));
    const page = await openRemotes();
    assert.deepEqual(page.rows(), ["2 Harmony remote with a screen | Slot 2"]);
    assert.doesNotMatch(page.html(), /data-model/);
  });
});

describe("with a model kept for six remotes", () => {
  // The first stays paired in slot 2, picked before the five that took turns in slot 3.
  const paired = screen("");
  const turn = (i) => screen("", { DeviceIndex: "3", RFID: `410000000${i}` });
  const set = ({ RFID }, skinId) => post("/api/remote-model", { rfid: RFID, skinId });
  const kept = async () => (await list()).modelOverrides;
  const six = { 2000000001: "112", 4100000001: "111", 4100000002: "111", 4100000003: "111", 4100000004: "111", 4100000005: "111" };

  beforeEach(async () => {
    await radio(paired, turn(1));
    await set(paired, 112);
    for (let i = 1; i <= 5; i++) {
      await radio(paired, turn(i));
      await set(turn(i), 111);
    }
    assert.deepEqual(await kept(), six);
  });

  it("a seventh replaces the oldest that isn't paired any more, and the paired one keeps its own", async () => {
    await radio(paired, turn(6));
    const page = await openRemotes();
    await page.choose(turn(6).RFID, 111);
    const { 4100000001: _, ...others } = six;
    assert.deepEqual(await kept(), { ...others, 4100000006: "111" });
    assert.deepEqual((await openRemotes()).rows(), [
      "2 Harmony 950 | Slot 2 · model set manually · same buttons as slot 3",
      "3 Harmony Elite | Slot 3 · model set manually · same buttons as slot 2",
    ]);
  });

  it("a seventh changes nothing while a paired remote may be missing from the radio's list", async () => {
    await post("/api/sim/remotes", { devices: [turn(6)], partial: true });
    const page = await openRemotes();
    await page.choose(turn(6).RFID, 111);
    assert.match(snackbars.innerHTML.replaceAll("&#39;", "'"),
      /is-error.*Six remotes already have a model, and the hub couldn't tell which of them are still paired, so the model wasn't changed\. Try again\./);
    assert.deepEqual(choices(page, turn(6).RFID).chosen, ["Automatic"]);
    assert.deepEqual(await kept(), six);
    // One that has a model needs no room made.
    await post("/api/sim/remotes", { devices: [turn(5)], partial: true });
    assert.equal((await set(turn(5), 100)).status, 200);
    assert.deepEqual(await kept(), { ...six, 4100000005: "100" });
    assert.equal((await set(turn(5), 0)).status, 200);
    const { 4100000005: _, ...others } = six;
    assert.deepEqual(await kept(), others);
  });
});

describe("POST /api/remote-model in the simulator refuses what the hub refuses", () => {
  const set = (body, headers) => post("/api/remote-model", body, headers);
  const good = { rfid: "2000000001", skinId: 111 };

  it("keeps what was saved", async () => {
    await radio(SMART, screen(""), COMPANION);
    assert.equal((await set(good)).status, 200);
    const cases = [
      ...[-1, 1, 98, 101, 110, 113].map((skinId) => [400, { ...good, skinId }]),
      ...['{"rfid":"2000000001","skinId":"111"}', '{"rfid":"2000000001","skinId":111.0}', '{"rfid":"2000000001"}', '{"rfid":2000000001,"skinId":111}',
        '{"remote":{"rfid":"2000000001","skinId":111}}', "{}"].map((raw) => [400, raw]),
      [409, { ...good, rfid: SMART.RFID }],
      [409, { ...good, rfid: COMPANION.RFID }],
      [404, { ...good, rfid: "2000000009" }],
      [404, { ...good, rfid: "9000000001" }], // the hub's own
      [403, { ...good, skinId: 112 }, { "Content-Type": "text/plain" }],
      [403, { ...good, skinId: 112 }, { Origin: "http://evil.example" }],
    ];
    for (const [status, body, headers] of cases) {
      assert.equal((await set(body, headers)).status, status, JSON.stringify(body));
      assert.deepEqual((await list()).modelOverrides, { 2000000001: "111" }, JSON.stringify(body));
    }
    await post("/api/sim/multi-remote", { on: false, radioHung: true });
    assert.equal((await set({ ...good, skinId: 112 })).status, 502);
    await post("/api/sim/multi-remote", { on: false, radioHung: false });
    const pairing = post("/api/remote-pair", { seconds: 10 });
    await new Promise((resolve) => setTimeout(resolve, 300));
    assert.equal((await set({ ...good, skinId: 112 })).status, 409);
    await pairing;
    assert.deepEqual((await list()).modelOverrides, { 2000000001: "111" });
  });

  it("takes each of the seven models, and 0 for automatic", async () => {
    await radio(screen(""));
    for (const skinId of SCREEN_SKIN_IDS) {
      assert.deepEqual((await (await set({ ...good, skinId })).json()).modelOverrides, { 2000000001: String(skinId) });
    }
    assert.deepEqual((await (await set({ ...good, skinId: 0 })).json()).modelOverrides, {});
  });
});
