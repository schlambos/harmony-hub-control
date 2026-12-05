// Tap or hold: the gesture phases of a repeat key (views/key-repeat.js) over
// the real gateway transport (js/api.js, js/gateway/client.js), exactly as
// the gateway serves them, with a recording WebSocket and a manual clock.
// Deterministic: the repeat helper's timers run on the test's clock, and
// every answer is delivered by the test at a chosen time.
//
// What is checked here is the page's side of the contract: which gateway
// operations a gesture sends, when, and in which order. The engine frames
// those operations become are checked against the gateway and the fake hub
// in gesture.test.mjs.

import assert from "node:assert/strict";
import path from "node:path";
import test from "node:test";
import { pathToFileURL } from "node:url";
import { FakeSocket, GATEWAY, LG_TV, resetHub, stageFromGateway, writeResult } from "./lib.mjs";

const latest = () => FakeSocket.all.at(-1);
const flush = () => new Promise((resolve) => setImmediate(resolve));

function gatewayState() {
  return {
    hub: { connection: "online", lastError: null, retryInMs: null },
    activity: { id: "-1", status: "off", statusCode: 0, fresh: true, stateVersion: 1, updatedAt: 0, staleSince: null },
    transition: { active: null, last: null },
    config: { status: "ready", catalogVersion: 1, revision: "r", configVersion: 1, loadedAt: 0, error: null },
    ready: true, notReady: [],
  };
}

// The gateway's production pacing: renew every 200 ms, lease 700 ms, 30 s cap.
const LIMITS = { maxMessageBytes: 16384, maxInflight: 4, commandRatePerSecond: 8, commandBurst: 8, commandMaxAgeMs: 250,
  holdRenewEveryMs: 200, holdLeaseMs: 700, holdMaxMs: 30000 };

/** A manual clock for the repeat helper's timers. */
class Clock {
  now = 0;
  #seq = 0;
  #timers = new Map();
  setTimeout = (fn, ms) => this.#add(fn, ms, 0);
  setInterval = (fn, ms) => this.#add(fn, ms, ms);
  clearTimeout = (id) => { this.#timers.delete(id); };
  clearInterval = (id) => { this.#timers.delete(id); };
  #add(fn, ms, every) {
    const id = ++this.#seq;
    this.#timers.set(id, { at: this.now + Math.max(0, Number(ms) || 0), fn, every });
    return id;
  }
  get pending() {
    return this.#timers.size;
  }
  /** Move to `at` (ms since the test began), running every timer due on the way, in order. */
  async to(at) {
    for (;;) {
      const due = [...this.#timers].filter(([, t]) => t.at <= at).sort((a, b) => a[1].at - b[1].at || a[0] - b[0])[0];
      if (!due) break;
      const [id, timer] = due;
      this.now = timer.at;
      if (timer.every) timer.at += timer.every;
      else this.#timers.delete(id);
      timer.fn();
      await flush();
    }
    this.now = Math.max(this.now, at);
    await flush();
  }
}

let api;
let repeat;
let gateway;
let socket;
let clock;
let log; // [{ at, op, … }] the frames the page sent, stamped with the test clock
const sequences = {};

test.before(async () => {
  await resetHub();
  const catalog = await (await fetch(`${GATEWAY}/api/catalog`)).json();
  const dir = await stageFromGateway();
  globalThis.WebSocket = FakeSocket;
  globalThis.location = { protocol: "http:", host: "gateway.test" };
  const load = (p) => import(pathToFileURL(path.join(dir, p)).href);
  await load("js/state.js");
  api = await load("js/api.js");
  repeat = await load("js/views/key-repeat.js");
  gateway = (await load("js/gateway/runtime.js")).gateway;
  gateway.start();
  connect(catalog);
  // The commands these tests use, as the fixture's catalog marks them.
  const lg = catalog.devices.find((d) => d.id === LG_TV);
  const flags = (name) => lg.commands.find((c) => c.name === name);
  for (const name of ["DirectionLeft", "DirectionRight", "DirectionUp", "DirectionDown", "VolumeUp", "ChannelUp"]) {
    assert.equal(flags(name)?.holdable, true, `${name} is holdable in the fixture`);
  }
  assert.equal(flags("PowerToggle")?.holdable, false, "PowerToggle is not holdable in the fixture");
});

test.after(() => {
  gateway.stop();
  writeResult("model-gesture-sequences", sequences);
});

let catalogForReconnect;
function connect(catalog) {
  catalogForReconnect = catalog;
  socket = latest();
  const send = socket.send.bind(socket);
  socket.send = (text) => {
    send(text);
    const frame = socket.sent.at(-1);
    log?.push({ at: clock?.now ?? 0, op: frame.op, holdId: frame.holdId, command: frame.command, id: frame.id });
  };
  socket.open();
  socket.deliver({ type: "hello", protocol: 1, clientId: `c${FakeSocket.all.length}`, gateway: { version: "t", startedAt: 1 },
    state: gatewayState(), catalog, limits: LIMITS });
}

test.beforeEach(() => {
  clock = new Clock();
  log = [];
});

test.afterEach(async () => {
  // Answer whatever is left so no request outlives its test.
  await answerAll();
  assert.equal(repeat.activeHoldCount(), 0, "no gesture left running");
  assert.equal(api.trackedGestureCount(), 0, "api.js keeps no gesture after its release");
  assert.equal(clock.pending, 0, "no timer left behind");
});

/* -- helpers --------------------------------------------------------------------------------- */

const ops = (...names) => log.filter((f) => names.length === 0 || names.includes(f.op));
const wire = () => log.map((f) => `${f.at} ${f.op}${f.command ? ` ${f.command}` : ""}`);
const frameOf = (entry) => socket.sent.find((f) => f.id === entry.id);

function answer(entry, { ok = true, result = {}, error } = {}) {
  socket.deliver(ok ? { type: "ack", id: entry.id, ok: true, result } : { type: "ack", id: entry.id, ok: false, error });
  entry.answered = true;
}

async function answerAll() {
  for (const entry of log) {
    if (!entry.answered && entry.op) answer(entry, { result: entry.op === "hold.renew" ? { leaseMs: 700 } : {} });
  }
  await flush();
}

/** Answer each renewal as soon as it is sent (the gateway answers them from memory). */
function autoRenew() {
  for (const entry of log) {
    if (entry.op === "hold.renew" && !entry.answered) answer(entry, { result: { leaseMs: 700 } });
  }
}

/**
 * A repeat key's gesture as remote-pad.js runs it (repeatCommand): startRepeat
 * at the pointerdown with send = api.irSend with the key's status and holdId.
 */
async function press(command, { deviceId = LG_TV } = {}) {
  const ends = [];
  const stop = repeat.startRepeat(
    (status, holdId) => api.irSend({ deviceId, command, status, holdId }),
    { timers: clock, onEnd: (error, reason) => ends.push({ reason, code: error?.data?.code ?? null }) },
  );
  // The tap goes out in the same turn (a microtask), before any timer can run.
  await flush();
  return { stop, ends };
}

const okTap = { result: { deviceId: LG_TV } };

/* -- short taps -------------------------------------------------------------------------------- */

for (const ms of [40, 100, 250]) {
  test(`a ${ms} ms tap on a D-pad arrow sends exactly one command.send and no hold`, async () => {
    const g = await press("DirectionRight");
    await flush();
    assert.deepEqual(wire(), ["0 command.send DirectionRight"], "the tap goes out at once, on the pointerdown");
    assert.equal(frameOf(ops("command.send")[0]).deviceId, LG_TV);
    await clock.to(20);
    answer(ops("command.send")[0], okTap);
    await clock.to(ms);
    g.stop();
    await clock.to(2000);
    assert.deepEqual(wire(), ["0 command.send DirectionRight"]);
    assert.deepEqual(g.ends, []);
    sequences[`tap ${ms} ms`] = wire();
  });
}

test("a tap whose answer comes after the release, or after the threshold, is still one command.send", async () => {
  // Released at 40 ms, answered at 300 ms.
  let g = await press("DirectionLeft");
  await clock.to(40);
  g.stop();
  await clock.to(300);
  answer(ops("command.send")[0], okTap);
  await clock.to(2000);
  // Released at 100 ms, answered at 600 ms (past the threshold): the gesture is over, no hold.
  g = await press("DirectionLeft");
  await clock.to(2100);
  g.stop();
  await clock.to(2600);
  answer(ops("command.send")[1], okTap);
  await clock.to(4000);
  assert.deepEqual(wire(), ["0 command.send DirectionLeft", "2000 command.send DirectionLeft"]);
  sequences["late answers"] = wire();
});

test("separate quick taps on one arrow, and alternating Left and Right, are each one command, in order", async () => {
  const keys = ["DirectionRight", "DirectionRight", "DirectionRight", "DirectionLeft", "DirectionRight", "DirectionLeft", "DirectionRight"];
  let at = 0;
  for (const key of keys) {
    const g = await press(key);
    await clock.to(at + 15);
    answer(ops("command.send").at(-1), okTap);
    await clock.to(at + 60);
    g.stop();
    at += 150; // a fast but deliberate tapping pace
    await clock.to(at);
  }
  await clock.to(at + 1000);
  assert.deepEqual(ops().map((f) => f.op), keys.map(() => "command.send"), "nothing but taps, none merged or dropped");
  assert.deepEqual(ops().map((f) => f.command), keys);
  sequences["quick taps"] = wire();
});

/* -- a sustained hold ---------------------------------------------------------------------------- */

test("a sustained hold: one tap, nothing before 380 ms, one hold.start, paced renewals, one release", async () => {
  const g = await press("DirectionRight");
  await clock.to(30);
  answer(ops("command.send")[0], okTap);
  await clock.to(379);
  assert.deepEqual(wire(), ["0 command.send DirectionRight"], "no hold before the threshold");
  await clock.to(380);
  assert.equal(ops("hold.start").length, 1, "promoted at the threshold");
  const start = ops("hold.start")[0];
  assert.equal(start.at, 380);
  assert.equal(frameOf(start).command, "DirectionRight");
  assert.equal(frameOf(start).deviceId, LG_TV);
  await clock.to(420);
  answer(start, { result: { holdId: start.holdId, confirmed: true } });
  await flush();
  for (let t = 440; t <= 1500; t += 20) {
    await clock.to(t);
    autoRenew();
  }
  g.stop();
  await flush();
  const release = ops("hold.release");
  assert.equal(release.length, 1);
  assert.equal(release[0].holdId, start.holdId, "the release names the hold");
  assert.equal(release[0].at, 1500, "released at once");
  const renewals = ops("hold.renew");
  assert.equal(renewals[0].at, 420, "the first renewal follows the start's answer");
  assert.ok(renewals.length >= 6 && renewals.length <= 7, `renewals every 200 ms: ${renewals.map((r) => r.at)}`);
  for (let i = 1; i < renewals.length; i += 1) assert.equal(renewals[i].at - renewals[i - 1].at, 200);
  assert.ok(renewals.every((r) => r.holdId === start.holdId));
  assert.equal(ops("command.send").length, 1, "no further discrete command at the promotion");
  await clock.to(3000);
  assert.equal(ops("hold.renew").length, renewals.length, "no renewal after the release");
  assert.deepEqual(g.ends, []);
  sequences["sustained hold 1500 ms"] = wire();
});

/* -- around the threshold ---------------------------------------------------------------------- */

test("released 1 ms before the threshold: no hold.start, no hold.release", async () => {
  const g = await press("DirectionUp");
  await clock.to(10);
  answer(ops("command.send")[0], okTap);
  await clock.to(379);
  g.stop();
  await clock.to(2000);
  assert.deepEqual(wire(), ["0 command.send DirectionUp"]);
  sequences["release at 379 ms"] = wire();
});

test("released right after the threshold: the hold.start is released at once, before its answer", async () => {
  const g = await press("DirectionDown");
  await clock.to(10);
  answer(ops("command.send")[0], okTap);
  await clock.to(381);
  g.stop();
  await flush();
  assert.deepEqual(wire(), ["0 command.send DirectionDown", "380 hold.start DirectionDown", "381 hold.release"]);
  const start = ops("hold.start")[0];
  assert.equal(ops("hold.release")[0].holdId, start.holdId);
  assert.ok(!start.answered, "the release did not wait for the start's answer");
  // The gateway cancelled the unsent press: a quiet end, nothing more.
  answer(start, { ok: false, error: { code: "cancelled", message: "released", outcome: "not_sent" } });
  await clock.to(2000);
  assert.equal(log.length, 3);
  assert.deepEqual(g.ends, [{ reason: "ended", code: "cancelled" }]);
  sequences["release at 381 ms"] = wire();
});

/* -- a slow answer to the tap ---------------------------------------------------------------- */

test("a tap answered after the threshold promotes only if the key is still held then", async () => {
  // Still held: promoted the moment the answer arrives (600 ms), not before.
  let g = await press("DirectionRight");
  await clock.to(500);
  assert.deepEqual(ops().map((f) => f.op), ["command.send"], "nothing more while the tap is unanswered");
  await clock.to(600);
  answer(ops("command.send")[0], okTap);
  await flush();
  assert.equal(ops("hold.start").length, 1);
  assert.equal(ops("hold.start")[0].at, 600);
  answer(ops("hold.start")[0]);
  await clock.to(900);
  autoRenew();
  g.stop();
  await flush();
  assert.equal(ops("hold.release").length, 1);
  sequences["tap answered at 600 ms, held 900 ms"] = wire();

  // Let go at 500 ms, answered at 600 ms: no hold, ever.
  log.length = 0;
  g = await press("DirectionRight");
  await clock.to(1500);
  g.stop();
  await clock.to(1600);
  answer(ops("command.send")[0], okTap);
  await clock.to(4000);
  assert.deepEqual(ops().map((f) => f.op), ["command.send"]);
});

test("a refused or unknown tap is never promoted, whenever its answer comes", async () => {
  const refusals = [
    { code: "engine_error", message: "refused", engineCode: 403, engineMessage: "Forbidden" },
    { code: "rate_limited", message: "x", scope: "client", retryAfterMs: 100 },
    { code: "timeout", message: "no answer", outcome: "unknown" },
    { code: "hub_disconnected", message: "dropped", outcome: "unknown" },
  ];
  for (const [i, error] of refusals.entries()) {
    for (const at of [100, 700]) {
      log.length = 0;
      const base = clock.now;
      const g = await press("DirectionLeft");
      await clock.to(base + at);
      answer(ops("command.send")[0], { ok: false, error });
      await clock.to(base + 2000);
      assert.deepEqual(ops().map((f) => f.op), ["command.send"], `${error.code} at ${at} ms: no hold`);
      assert.equal(g.ends.length, 1);
      assert.equal(g.ends[0].reason, "failed");
      assert.equal(g.ends[0].code, error.code);
      g.stop(); // the pointerup that follows
      await clock.to(base + 2500);
      assert.deepEqual(ops().map((f) => f.op), ["command.send"], `${error.code}: nothing on let-go`);
      if (i === 0 && at === 700) sequences["engine refusal at 700 ms"] = wire();
    }
  }
});

/* -- a refused or unknown promotion ---------------------------------------------------------- */

test("a refused hold.start ends the gesture without a release; an unknown one is still released", async () => {
  let g = await press("VolumeUp");
  await clock.to(10);
  answer(ops("command.send")[0], okTap);
  await clock.to(380);
  answer(ops("hold.start")[0], { ok: false, error: { code: "rate_limited", message: "x", scope: "client", retryAfterMs: 100 } });
  await clock.to(900);
  g.stop();
  await clock.to(1200);
  assert.deepEqual(ops().map((f) => f.op), ["command.send", "hold.start"], "refused: nothing to release, no renewal");
  assert.equal(g.ends[0].reason, "failed");

  log.length = 0;
  g = await press("VolumeUp");
  await clock.to(1210);
  answer(ops("command.send")[0], okTap);
  await clock.to(1580);
  answer(ops("hold.start")[0], { ok: false, error: { code: "timeout", message: "no answer", outcome: "unknown" } });
  await flush();
  assert.deepEqual(ops().map((f) => f.op), ["command.send", "hold.start", "hold.release"], "it may have started: released");
  assert.equal(ops("hold.release")[0].holdId, ops("hold.start")[0].holdId);
  g.stop();
  await clock.to(3000);
  assert.equal(ops("hold.release").length, 1, "released once");
});

/* -- commands that can't be held --------------------------------------------------------------- */

test("a command the catalog marks not holdable is sent once, however long the key is held", async () => {
  const g = await press("PowerToggle");
  await clock.to(10);
  answer(ops("command.send")[0], okTap);
  await clock.to(3000);
  g.stop();
  await clock.to(4000);
  assert.deepEqual(wire(), ["0 command.send PowerToggle"]);
});

/* -- cancellation ------------------------------------------------------------------------------ */

test("a view change, hidden page or catalog change (releaseAllHolds) before the threshold prevents any promotion", async () => {
  // The tap answered, the key let go by the shell at 200 ms, the pointer still down.
  let g = await press("DirectionRight");
  await clock.to(20);
  answer(ops("command.send")[0], okTap);
  await clock.to(200);
  repeat.releaseAllHolds();
  await clock.to(2000);
  assert.deepEqual(ops().map((f) => f.op), ["command.send"]);
  g.stop();

  // The tap unanswered when the shell lets go; its later success doesn't resurrect the gesture.
  log.length = 0;
  g = await press("DirectionRight");
  await clock.to(2200);
  repeat.releaseAllHolds();
  await clock.to(2700);
  answer(ops("command.send")[0], okTap);
  await clock.to(5000);
  assert.deepEqual(ops().map((f) => f.op), ["command.send"]);
  g.stop();
});

test("releaseAllHolds after the promotion releases the hold at once", async () => {
  const g = await press("ChannelUp");
  await clock.to(10);
  answer(ops("command.send")[0], okTap);
  await clock.to(380);
  answer(ops("hold.start")[0]);
  await clock.to(500);
  autoRenew();
  repeat.releaseAllHolds();
  await flush();
  assert.equal(ops("hold.release").length, 1);
  assert.equal(ops("hold.release")[0].at, 500);
  g.stop();
  await clock.to(2000);
  assert.equal(ops("hold.release").length, 1, "released once");
});

test("a lost connection ends the gesture: no promotion, nothing replayed on the next socket", async () => {
  const g = await press("DirectionLeft");
  await clock.to(100);
  const old = socket;
  old.drop();
  await flush();
  assert.equal(repeat.activeHoldCount(), 0, "the gesture ended with the socket");
  assert.deepEqual(g.ends.map((e) => e.code), ["connection_lost"], "the unanswered tap reports its lost answer");
  await clock.to(2000);
  assert.deepEqual(ops().map((f) => f.op), ["command.send"]);
  // The page reconnects (its own backoff) and gets a new hello: nothing is sent again.
  const until = Date.now() + 5000;
  while (latest() === old && Date.now() < until) await new Promise((resolve) => setTimeout(resolve, 10));
  assert.notEqual(latest(), old, "reconnected");
  connect(catalogForReconnect);
  await clock.to(4000);
  assert.deepEqual(ops().map((f) => f.op), ["command.send"], "no replay after the reconnect");
  g.stop();
  for (const entry of log) entry.answered = true; // its socket is gone
});

test("a hold.ended from the gateway, and a renewal that finds no hold, end the gesture", async () => {
  let g = await press("VolumeUp");
  await clock.to(10);
  answer(ops("command.send")[0], okTap);
  await clock.to(380);
  const start = ops("hold.start")[0];
  answer(start);
  await clock.to(600);
  autoRenew();
  socket.deliver({ type: "hold.ended", holdId: start.holdId, reason: "lease_expired" });
  await clock.to(1500);
  assert.equal(g.ends[0].reason, "ended");
  assert.equal(ops("hold.release").length, 1, "let go (the gateway answers hold_not_active)");
  const renewals = ops("hold.renew").length;
  await clock.to(2500);
  assert.equal(ops("hold.renew").length, renewals, "no renewal after the end");
  g.stop();

  log.length = 0;
  g = await press("VolumeUp");
  await clock.to(2510);
  answer(ops("command.send")[0], okTap);
  await clock.to(2880);
  answer(ops("hold.start")[0]);
  await flush();
  answer(ops("hold.renew")[0], { ok: false, error: { code: "hold_not_active", message: "no hold" } });
  await clock.to(3500);
  assert.equal(g.ends[0].reason, "ended");
  assert.equal(ops("hold.renew").length, 1);
  g.stop();
});

test("a hold longer than the gateway's cap is ended here too", async () => {
  const g = await press("VolumeDown");
  await clock.to(10);
  answer(ops("command.send")[0], okTap);
  await clock.to(380);
  answer(ops("hold.start")[0]);
  for (let t = 400; t <= 31200; t += 200) {
    await clock.to(t);
    autoRenew();
  }
  assert.deepEqual(g.ends.map((e) => e.reason), ["cap"]);
  assert.equal(ops("hold.release").length, 1);
  g.stop();
});

/* -- the transport on its own -------------------------------------------------------------------- */

test("api.js sends hold operations only for a gesture that was pressed and not yet let go", async () => {
  const send = (status, holdId, command = "DirectionRight") => api.irSend({ deviceId: LG_TV, command, status, holdId });
  // Never pressed: a "hold" or "release" stays in the page.
  await send("hold", "neverpressed01");
  await send("release", "neverpressed01");
  // Let go before the promotion: a late "hold" (a stale timer) starts nothing.
  const tap = send("press", "letgobefore001");
  answer(ops("command.send")[0], okTap);
  await tap;
  await send("release", "letgobefore001");
  await send("hold", "letgobefore001");
  assert.deepEqual(ops().map((f) => f.op), ["command.send"]);
  // The same holdId can't press twice while it runs.
  const first = send("press", "pressedtwice01");
  await assert.rejects(send("press", "pressedtwice01"), (e) => e.data.code === "hold_id_reused");
  answer(ops("command.send")[1], okTap);
  await first;
  await send("release", "pressedtwice01");
  assert.equal(ops("command.send").length, 2);
  // A refused tap: nothing to start or release.
  const refused = send("press", "refusedtap0001");
  answer(ops("command.send")[2], { ok: false, error: { code: "busy", message: "x", reason: "queue_full", outcome: "not_sent" } });
  await assert.rejects(refused, (e) => e.data.code === "busy");
  await send("hold", "refusedtap0001");
  await send("release", "refusedtap0001");
  assert.deepEqual(ops().map((f) => f.op), ["command.send", "command.send", "command.send"]);
  // A plain command (no status) is a command.send, as before.
  const plain = api.irSend({ deviceId: LG_TV, command: "DirectionRight" });
  answer(ops("command.send")[3], okTap);
  await plain;
  assert.equal(ops().length, 4);
});
