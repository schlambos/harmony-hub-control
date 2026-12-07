// Tap or hold on a repeat key, in a real browser, through the gateway to the
// local fake hub (tests/devserver.py). Development only; no real hub.
//
// A quick tap on a D-pad arrow (or volume, channel) is ONE discrete command:
// command.send, which the gateway sends as one engine "pressrelease" with
// count 1. Only a key still held 380 ms after its pointerdown becomes a hold
// (hold.start: engine press, heartbeats, release). The tests record what the
// page sent (with the page's own clock, next to the pointer events) and what
// the fake hub's engine received (with the hub's clock), and write both to
// RESULTS/gesture-<engine>.json.
//
// What a fake hub can't show: how a real device's focus moves. That needs
// the real hub and device (see the summary of this change).
//
// BROWSER=chromium (default) or webkit.

import assert from "node:assert/strict";
import test from "node:test";
import { chromium, webkit } from "playwright";
import { GATEWAY, LG_TV, SMART_TV, control, hubFrames, openGateway, resetHub, setHidden, simFixture, sleep, waitFor, writeResult } from "./lib.mjs";

const ENGINE = process.env.BROWSER ?? "chromium";
const THRESHOLD_MS = 380;
let browser;
const report = [];

test.before(async () => {
  browser = await { chromium, webkit }[ENGINE].launch();
});
test.after(async () => {
  await browser?.close();
  await resetHub();
  writeResult(`gesture-${ENGINE}`, report);
});
test.beforeEach(async () => {
  await resetHub();
});

/* -- recording ---------------------------------------------------------------------------------- */

/** In the page: pointer and click events on keys, the frames the page sends and the acks it gets, on one clock. */
function instrument() {
  window.__trace = [];
  const now = () => Math.round(performance.now() * 10) / 10;
  for (const type of ["pointerdown", "pointerup", "pointercancel", "click"]) {
    // Capture on window: recorded before the key's own handlers run, in the same task.
    window.addEventListener(type, (event) => {
      const key = event.target?.closest?.("[data-key]");
      if (key) window.__trace.push({ t: now(), ev: type, key: key.dataset.key, pointerType: event.pointerType ?? null, detail: event.detail });
    }, true);
  }
  const send = WebSocket.prototype.send;
  WebSocket.prototype.send = function (data) {
    try {
      const f = JSON.parse(data);
      window.__trace.push({ t: now(), op: f.op, id: f.id, command: f.command ?? null, holdId: f.holdId ?? null });
    } catch (_) {}
    return send.call(this, data);
  };
  const Native = window.WebSocket;
  window.WebSocket = class extends Native {
    constructor(...args) {
      super(...args);
      this.addEventListener("message", (m) => {
        try {
          const f = JSON.parse(m.data);
          if (f.type === "ack") window.__trace.push({ t: now(), ack: f.id, ok: f.ok, code: f.error?.code ?? null });
        } catch (_) {}
      });
    }
  };
}

const CONTROL_OPS = new Set(["command.send", "hold.start", "hold.renew", "hold.release"]);

async function open(hash = `#devices/${LG_TV}`, options = {}) {
  const opened = await openGateway(browser, { hash, init: instrument, ...options });
  await opened.page.waitForSelector(hash.startsWith("#devices") ? ".pad" : "#view-remote [data-key]");
  return opened;
}

async function trace(page) {
  return page.evaluate(() => window.__trace.splice(0));
}

/** Page-side summary from a trace: the gesture's length and the control operations relative to its pointerdown. */
function pageSide(entries) {
  const down = entries.find((e) => e.ev === "pointerdown");
  const up = entries.find((e) => e.ev === "pointerup" || e.ev === "pointercancel");
  const t0 = down?.t ?? entries[0]?.t ?? 0;
  const sent = entries.filter((e) => CONTROL_OPS.has(e.op));
  const acks = new Map(entries.filter((e) => e.ack).map((e) => [e.ack, e]));
  return {
    heldMs: down && up ? Math.round(up.t - down.t) : null,
    ops: sent.map((e) => e.op),
    timeline: sent.map((e) => {
      const ack = acks.get(e.id);
      return `${(e.t - t0).toFixed(0)} ${e.op}${e.command ? ` ${e.command}` : ""}${ack ? ` (ack +${(ack.t - e.t).toFixed(0)}${ack.ok ? "" : ` ${ack.code}`})` : ""}`;
    }),
    sent,
    acks,
    t0,
  };
}

/** The engine's side: holdaction frames as "status:command" and their times from the first one (hub clock). */
async function engineSide() {
  const frames = (await hubFrames()).filter((f) => f.cmd === "harmony.engine?holdaction");
  const t0 = frames[0]?.atMs ?? 0;
  return {
    frames: frames.map((f) => `${f.params.status}:${JSON.parse(f.params.action).command}`),
    counts: frames.map((f) => f.params.count ?? null),
    timeline: frames.map((f) => `${(f.atMs - t0).toFixed(0)} ${f.params.status}${f.params.count ? ` count=${f.params.count}` : ""} ${JSON.parse(f.params.action).command}`),
  };
}

function record(t, name, page, engine) {
  report.push({ case: name, engine: ENGINE, heldMs: page.heldMs, page: page.timeline, hub: engine.timeline });
  t.diagnostic(`${ENGINE} ${name}: held ${page.heldMs ?? "-"} ms | page: ${page.timeline.join(", ")} | engine: ${engine.timeline.join(", ")}`);
}

async function center(page, name, scope = ".pad") {
  const handle = await page.$(`${scope} [data-key="${name}"]`);
  await handle.scrollIntoViewIfNeeded();
  const box = await handle.boundingBox();
  return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
}

/** A real pointer gesture: press on the key's centre, keep it down `ms`, let go there. */
async function pointer(page, name, ms, { scope, during } = {}) {
  const p = await center(page, name, scope);
  await page.mouse.move(p.x, p.y);
  await page.mouse.down();
  if (during) await during();
  else await sleep(ms);
  await page.mouse.up();
}

/** Wait past the threshold and any late answer, so a wrong promotion would have shown. */
const settle = (ms = THRESHOLD_MS + 500) => sleep(ms);

/* -- short taps ------------------------------------------------------------------------------- */

test("short taps on a D-pad arrow are one command.send and one engine pressrelease (count 1) each, with no hold", async (t) => {
  const { context, page } = await open();
  for (const ms of [40, 100, 250]) {
    await control("reset", {});
    await trace(page);
    await pointer(page, "DirectionRight", ms);
    await settle();
    const ps = pageSide(await trace(page));
    const es = await engineSide();
    record(t, `tap ${ms} ms`, ps, es);
    assert.ok(ps.heldMs < THRESHOLD_MS, `the ${ms} ms tap was held ${ps.heldMs} ms in the page: not a short tap`);
    assert.deepEqual(ps.ops, ["command.send"], `${ms} ms: one discrete command`);
    assert.ok(ps.sent[0].t - ps.t0 < 50, "sent on the pointerdown, not later");
    assert.deepEqual(es.frames, ["pressrelease:DirectionRight"]);
    assert.deepEqual(es.counts, [1]);
  }
  await context.close();
});

test("separate quick taps on one arrow and alternating Left and Right are each one command, in order", async (t) => {
  const { context, page } = await open();
  await trace(page);
  const keys = ["DirectionRight", "DirectionRight", "DirectionRight", "DirectionLeft", "DirectionRight", "DirectionLeft", "DirectionRight"];
  for (const key of keys) {
    await pointer(page, key, 50);
    await sleep(150);
  }
  await settle();
  const ps = pageSide(await trace(page));
  const es = await engineSide();
  record(t, "quick taps R R R L R L R", ps, es);
  assert.deepEqual(ps.ops, keys.map(() => "command.send"), "no hold, nothing merged or dropped");
  assert.deepEqual(ps.sent.map((e) => e.command), keys);
  assert.deepEqual(es.frames, keys.map((k) => `pressrelease:${k}`));
  assert.ok(es.counts.every((c) => c === 1));
  await context.close();
});

/* -- a sustained hold ----------------------------------------------------------------------------- */

test("a sustained hold: one tap, a single promotion at the threshold, paced renewals and heartbeats, one release", async (t) => {
  const { context, page } = await open();
  await trace(page);
  await pointer(page, "DirectionRight", 1300);
  await waitFor(async () => (await engineSide()).frames.includes("release:DirectionRight"), { what: "release" });
  await sleep(400);
  const ps = pageSide(await trace(page));
  const es = await engineSide();
  record(t, "hold 1300 ms", ps, es);
  assert.ok(ps.heldMs >= 1000, `held ${ps.heldMs} ms`);
  assert.equal(ps.ops[0], "command.send", "the tap first, at once");
  assert.ok(ps.sent[0].t - ps.t0 < 50);
  const starts = ps.sent.filter((e) => e.op === "hold.start");
  assert.equal(starts.length, 1, "promoted once");
  assert.ok(starts[0].t - ps.t0 >= THRESHOLD_MS - 1, `no hold before ${THRESHOLD_MS} ms (at ${starts[0].t - ps.t0})`);
  assert.ok(starts[0].t - ps.t0 < THRESHOLD_MS + 150, `promoted at the threshold (at ${starts[0].t - ps.t0})`);
  assert.equal(ps.ops.filter((o) => o === "command.send").length, 1, "no discrete command at the promotion");
  const renewals = ps.sent.filter((e) => e.op === "hold.renew");
  assert.ok(renewals.length >= 3, `renewals ${renewals.length}`);
  const releases = ps.sent.filter((e) => e.op === "hold.release");
  assert.equal(releases.length, 1);
  assert.equal(releases[0].holdId, starts[0].holdId);
  assert.equal(ps.ops.at(-1), "hold.release", "nothing after the release");
  assert.deepEqual(es.frames.slice(0, 2), ["pressrelease:DirectionRight", "press:DirectionRight"]);
  assert.equal(es.frames.filter((f) => f.startsWith("pressrelease")).length, 1);
  assert.equal(es.frames.filter((f) => f === "press:DirectionRight").length, 1);
  assert.ok(es.frames.filter((f) => f === "hold:DirectionRight").length >= 2);
  assert.equal(es.frames.at(-1), "release:DirectionRight");
  await context.close();
});

/* -- around the threshold ----------------------------------------------------------------------- */

test("let go before the threshold: no hold; just after it: the hold is released at once", async (t) => {
  const { context, page } = await open();
  await trace(page);
  await pointer(page, "DirectionLeft", 300);
  await settle();
  let ps = pageSide(await trace(page));
  let es = await engineSide();
  record(t, "release at ~300 ms", ps, es);
  assert.ok(ps.heldMs < THRESHOLD_MS, `held ${ps.heldMs} ms`);
  assert.deepEqual(ps.ops, ["command.send"]);
  assert.deepEqual(es.frames, ["pressrelease:DirectionLeft"]);

  await control("reset", {});
  await pointer(page, "DirectionLeft", 470);
  await waitFor(async () => (await engineSide()).frames.some((f) => f.startsWith("release")), { what: "release" });
  await settle();
  ps = pageSide(await trace(page));
  es = await engineSide();
  record(t, "release at ~470 ms", ps, es);
  assert.ok(ps.heldMs > THRESHOLD_MS, `held ${ps.heldMs} ms`);
  assert.deepEqual(ps.ops.filter((o) => o !== "hold.renew"), ["command.send", "hold.start", "hold.release"]);
  assert.equal(es.frames[0], "pressrelease:DirectionLeft");
  assert.equal(es.frames.filter((f) => f === "press:DirectionLeft").length, 1);
  assert.equal(es.frames.at(-1), "release:DirectionLeft");
  await context.close();
});

/* -- slow, refused and unanswered taps ------------------------------------------------------------ */

test("a tap answered late promotes only while the key is still held; a quick tap answered late stays one command", async (t) => {
  const { context, page } = await open();
  await control("delay", { cmd: "harmony.engine?holdaction", ms: 600 });
  await trace(page);
  await pointer(page, "DirectionDown", 100);
  await sleep(1500);
  let ps = pageSide(await trace(page));
  let es = await engineSide();
  record(t, "tap 100 ms, answered after ~600 ms", ps, es);
  assert.deepEqual(ps.ops, ["command.send"]);
  assert.deepEqual(es.frames, ["pressrelease:DirectionDown"]);

  await control("reset", {});
  await control("delay", { cmd: "harmony.engine?holdaction", ms: 600 });
  await pointer(page, "DirectionDown", 1200);
  await waitFor(async () => (await engineSide()).frames.some((f) => f.startsWith("release")), { what: "release" });
  await sleep(800);
  ps = pageSide(await trace(page));
  es = await engineSide();
  record(t, "hold 1200 ms, tap answered after ~600 ms", ps, es);
  const tap = ps.sent[0];
  const start = ps.sent.find((e) => e.op === "hold.start");
  assert.equal(tap.op, "command.send");
  assert.ok(start, "promoted");
  assert.ok(ps.acks.get(tap.id).t <= start.t, "not before the tap's answer");
  assert.ok(start.t - ps.t0 >= 550, `promoted when the answer came (at ${start.t - ps.t0} ms), not at the threshold`);
  assert.equal(ps.sent.filter((e) => e.op === "hold.start").length, 1);
  assert.equal(ps.sent.filter((e) => e.op === "command.send").length, 1);
  assert.equal(es.frames.filter((f) => f.startsWith("pressrelease")).length, 1);
  assert.equal(es.frames.filter((f) => f === "press:DirectionDown").length, 1);
  assert.equal(es.frames.at(-1), "release:DirectionDown");
  await context.close();
});

test("a refused or unanswered tap is never promoted", async (t) => {
  const { context, page } = await open();
  await control("engine", { cmd: "harmony.engine?holdaction", code: 403, msg: "Forbidden" });
  await trace(page);
  await pointer(page, "DirectionUp", 900);
  await settle();
  let ps = pageSide(await trace(page));
  let es = await engineSide();
  record(t, "held 900 ms, tap refused (403)", ps, es);
  assert.deepEqual(ps.ops, ["command.send"]);
  assert.deepEqual(es.frames, ["pressrelease:DirectionUp"]);
  await page.waitForSelector(".snackbar.is-error");

  await control("reset", {});
  await control("silence", { cmd: "harmony.engine?holdaction", on: true });
  await pointer(page, "DirectionUp", 900);
  await settle();
  ps = pageSide(await trace(page));
  es = await engineSide();
  record(t, "held 900 ms, tap unanswered", ps, es);
  assert.deepEqual(ps.ops, ["command.send"], "nothing more while the tap's outcome is open");
  assert.deepEqual(es.frames, ["pressrelease:DirectionUp"]);
  await context.close();
});

/* -- the gesture ends before the threshold ------------------------------------------------------- */

test("a hidden page, a view change or a lost connection before the threshold prevents the promotion", async (t) => {
  let { context, page } = await open();
  await trace(page);
  await pointer(page, "DirectionRight", 0, { during: async () => {
    await sleep(150);
    await setHidden(page, true);
    await sleep(700);
  } });
  await setHidden(page, false);
  await settle();
  let ps = pageSide(await trace(page));
  let es = await engineSide();
  record(t, "hidden at ~150 ms, pointer up at ~850 ms", ps, es);
  assert.deepEqual(ps.ops, ["command.send"]);
  assert.deepEqual(es.frames, ["pressrelease:DirectionRight"]);

  // The tap's answer is slow, and the view changes before it arrives.
  await control("reset", {});
  await control("delay", { cmd: "harmony.engine?holdaction", ms: 600 });
  await pointer(page, "DirectionRight", 0, { during: async () => {
    await sleep(150);
    await page.evaluate(() => { location.hash = "#activities"; });
    await sleep(900);
  } });
  await settle();
  ps = pageSide(await trace(page));
  es = await engineSide();
  record(t, "view change at ~150 ms, tap answered at ~600 ms", ps, es);
  assert.deepEqual(ps.ops, ["command.send"]);
  assert.deepEqual(es.frames, ["pressrelease:DirectionRight"]);
  await context.close();

  await control("reset", {});
  ({ context, page } = await open());
  await trace(page);
  await pointer(page, "DirectionLeft", 0, { during: async () => {
    await sleep(100);
    await control("gateway-down", { down: true });
    await sleep(800);
  } });
  await control("gateway-down", { down: false });
  await waitFor(() => page.evaluate(() => document.getElementById("connBanner").hidden), { timeout: 10000, what: "reconnected" });
  await settle();
  ps = pageSide(await trace(page));
  es = await engineSide();
  record(t, "gateway gone at ~100 ms, back after", ps, es);
  assert.ok(!ps.ops.includes("hold.start"), "no promotion");
  assert.deepEqual(es.frames, ["pressrelease:DirectionLeft"], "nothing replayed after the reconnect");
  await context.close();
});

/* -- click, keyboard, touch, the activity remote ----------------------------------------------- */

test("a pointer tap with its click, keyboard activation and a touch tap each send one command", async (t) => {
  let { context, page } = await open();
  await trace(page);
  // A normal mouse click: pointerdown, pointerup, click (detail 1).
  await page.click('.pad [data-key="DirectionRight"]');
  await page.click('.pad [data-key="Select"]');
  await settle();
  let entries = await trace(page);
  let ps = pageSide(entries);
  let es = await engineSide();
  record(t, "mouse click DirectionRight, then OK", ps, es);
  assert.equal(entries.filter((e) => e.ev === "click").length, 2, "each click arrived");
  assert.deepEqual(ps.ops, ["command.send", "command.send"]);
  assert.deepEqual(es.frames, ["pressrelease:DirectionRight", "pressrelease:OK"]);

  // Keyboard: Enter and Space on a focused arrow (a click with detail 0).
  await control("reset", {});
  await page.focus('.pad [data-key="DirectionLeft"]');
  await page.keyboard.press("Enter");
  await sleep(200);
  await page.keyboard.press(" ");
  await settle();
  entries = await trace(page);
  ps = pageSide(entries);
  es = await engineSide();
  record(t, "keyboard Enter, Space on DirectionLeft", ps, es);
  assert.ok(entries.filter((e) => e.ev === "click").every((e) => e.detail === 0));
  assert.deepEqual(ps.ops, ["command.send", "command.send"]);
  assert.deepEqual(es.frames, ["pressrelease:DirectionLeft", "pressrelease:DirectionLeft"]);
  await context.close();

  // A touch tap (pointerType touch, then its click).
  ({ context, page } = await open(`#devices/${LG_TV}`, { contextOptions: { hasTouch: true } }));
  await control("reset", {});
  await trace(page);
  const p = await center(page, "DirectionDown");
  await page.touchscreen.tap(p.x, p.y);
  await settle();
  entries = await trace(page);
  ps = pageSide(entries);
  es = await engineSide();
  record(t, "touch tap DirectionDown", ps, es);
  assert.equal(entries.find((e) => e.ev === "pointerdown")?.pointerType, "touch");
  assert.deepEqual(ps.ops, ["command.send"]);
  assert.deepEqual(es.frames, ["pressrelease:DirectionDown"]);
  await context.close();
});

test("the activity remote's D-pad: a tap is one command, a hold is promoted once", async (t) => {
  await control("state", { activityId: SMART_TV, activityStatus: 2 });
  const { context, page } = await open("#remote");
  const arrow = await page.evaluate(() => ["DirectionRight", "DirectionLeft", "DirectionUp", "DirectionDown"]
    .find((k) => document.querySelector(`#view-remote [data-key="${k}"]:not([disabled])`)));
  assert.ok(arrow, "the activity maps a D-pad arrow");
  await control("reset", {});
  await trace(page);
  await pointer(page, arrow, 60, { scope: "#view-remote" });
  await settle();
  let ps = pageSide(await trace(page));
  let es = await engineSide();
  record(t, `activity remote tap ${arrow} 60 ms`, ps, es);
  assert.deepEqual(ps.ops, ["command.send"]);
  assert.equal(es.frames.length, 1);
  assert.match(es.frames[0], /^pressrelease:/);

  await control("reset", {});
  await pointer(page, arrow, 900, { scope: "#view-remote" });
  await waitFor(async () => (await engineSide()).frames.some((f) => f.startsWith("release")), { what: "release" });
  await sleep(300);
  ps = pageSide(await trace(page));
  es = await engineSide();
  record(t, `activity remote hold ${arrow} 900 ms`, ps, es);
  assert.deepEqual(ps.ops.filter((o) => o !== "hold.renew"), ["command.send", "hold.start", "hold.release"]);
  assert.equal(es.frames.filter((f) => f.startsWith("pressrelease")).length, 1);
  assert.equal(es.frames.filter((f) => /^press:/.test(f)).length, 1);
  await context.close();
});

/* -- a long-press action of its own --------------------------------------------------------------- */

test("a repeat key with its own long-press action keeps it: a tap sends the press, holding sends the long press, never a hold", async (t) => {
  // The fixture has no reachable repeat key with a long-press action; give one
  // activity's arrow such an action (another arrow of the same device) on the
  // fake hub, in every remote family's map of that activity (the web app
  // reads the 16414 map first).
  const ARROWS = ["DirectionRight", "DirectionLeft", "DirectionUp", "DirectionDown"];
  const catalog = await (await fetch(`${GATEWAY}/api/catalog`)).json();
  const devices = new Map(catalog.devices.map((d) => [d.id, d]));
  const same = (a, b) => a?.kind === "command" && b?.kind === "command" && a.deviceId === b.deviceId && a.command === b.command;
  let pick = null;
  for (const activity of catalog.activities) {
    const families = Object.values(activity.families);
    for (const key of ARROWS) {
      const press = families[0]?.keys[key]?.press;
      if (press?.kind !== "command" || !press.supported) continue;
      if (!families.every((f) => same(f.keys[key]?.press, press) && !f.keys[key].longPress)) continue;
      const other = ARROWS.find((k) => k !== press.command && devices.get(press.deviceId).commands.some((c) => c.name === k && c.supported));
      if (other) {
        pick = { activity, key, press, other };
        break;
      }
    }
    if (pick) break;
  }
  assert.ok(pick, "an activity with a supported D-pad arrow, the same in each family");
  const config = simFixture();
  let changed = 0;
  for (const map of config.mapList.ButtonMaps.filter((m) => String(m["ActivityId-"]) === pick.activity.id)) {
    for (const button of map.Buttons ?? []) {
      if (button.ButtonKey !== pick.key || button.ButtonAction?.__type !== "ButtonCommandAction") continue;
      button.ButtonLongPressAction = { ...button.ButtonAction, CommandName: pick.other, EventType: 2 };
      changed += 1;
    }
  }
  assert.ok(changed >= 1);
  config.revision = "arrow-long-press";
  await control("config", { config });
  await waitFor(async () => (await (await fetch(`${GATEWAY}/api/catalog`)).json()).revision === "arrow-long-press", { what: "catalog" });
  await control("state", { activityId: pick.activity.id, activityStatus: 2 });
  const { context, page } = await open("#remote");
  await page.waitForSelector(`#view-remote [data-key="${pick.key}"]:not([disabled])`);
  await control("reset", {});
  await trace(page);
  await pointer(page, pick.key, 60, { scope: "#view-remote" });
  await settle();
  let entries = await trace(page);
  let ps = pageSide(entries);
  let es = await engineSide();
  record(t, `long-press key ${pick.key}: tap 60 ms`, ps, es);
  assert.deepEqual(ps.ops, ["command.send"]);
  assert.equal(ps.sent[0].command, pick.press.command, "the short press");
  assert.ok(ps.sent[0].t >= entries.find((e) => e.ev === "pointerup").t, "sent on let-go, as in the web app");
  assert.deepEqual(es.frames, [`pressrelease:${pick.press.command}`]);

  await control("reset", {});
  await pointer(page, pick.key, 900, { scope: "#view-remote" });
  await settle();
  ps = pageSide(await trace(page));
  es = await engineSide();
  record(t, `long-press key ${pick.key}: held 900 ms`, ps, es);
  assert.deepEqual(ps.ops, ["command.send"], "one command, no hold");
  assert.equal(ps.sent[0].command, pick.other, "the long press");
  assert.deepEqual(es.frames, [`pressrelease:${pick.other}`]);
  await context.close();
});
