// The gateway's browser model and transport, run in node against the
// files exactly as the gateway serves them, with a scripted WebSocket.
// Also checks that the configuration rebuilt from the catalog gives the web
// app's own models (remote-model.js, control-power.js, state.js) the same
// results as the hub's raw configuration.

import assert from "node:assert/strict";
import path from "node:path";
import test from "node:test";
import { pathToFileURL } from "node:url";
import { FakeSocket, GATEWAY, REPO, resetHub, simFixture, sleep, stageFromGateway } from "./lib.mjs";

const latest = () => FakeSocket.all.at(-1);
const waitUntil = async (fn, ms = 2000) => {
  const end = Date.now() + ms;
  while (!fn()) {
    if (Date.now() > end) throw new Error("timed out");
    await sleep(5);
  }
};

function gatewayState({ id = "-1", status = "off", fresh = true, transition = null, hub = "online", catalogVersion = 1 } = {}) {
  return {
    hub: { connection: hub, lastError: null, retryInMs: null },
    activity: { id, status, statusCode: { off: 0, starting: 1, on: 2, stopping: 3 }[status] ?? null, fresh, stateVersion: 1,
      updatedAt: 0, staleSince: fresh ? null : 1 },
    transition: { active: transition, last: null },
    config: { status: "ready", catalogVersion, revision: "r", configVersion: 1, loadedAt: 0, error: null },
    ready: hub === "online", notReady: [],
  };
}

const LIMITS = { maxMessageBytes: 16384, maxInflight: 4, commandRatePerSecond: 8, commandBurst: 8, commandMaxAgeMs: 250,
  holdRenewEveryMs: 40, holdLeaseMs: 150, holdMaxMs: 3000 };

let dir;
let catalog;
let hub;
let api;
let repeat;
let gateway;
let shape;

test.before(async () => {
  await resetHub();
  catalog = await (await fetch(`${GATEWAY}/api/catalog`)).json();
  dir = await stageFromGateway();
  globalThis.WebSocket = FakeSocket;
  globalThis.location = { protocol: "http:", host: "gateway.test" };
  const load = (p) => import(pathToFileURL(path.join(dir, p)).href);
  hub = await load("js/state.js");
  api = await load("js/api.js");
  repeat = await load("js/views/key-repeat.js");
  gateway = (await load("js/gateway/runtime.js")).gateway;
  shape = await load("js/gateway/config-shape.js");
  gateway.start();
  latest().open();
  latest().deliver({ type: "hello", protocol: 1, clientId: "c1", gateway: { version: "t", startedAt: 1 },
    state: gatewayState(), catalog, limits: LIMITS });
});

test.after(() => gateway.stop());

/* -- the rebuilt configuration feeds the web app's models like the hub's own ---------------- */

test("rebuilt configuration gives the web app's models the hub configuration's results", async () => {
  const raw = simFixture();
  const rebuilt = shape.configFromCatalog(catalog);
  const model = await import(pathToFileURL(path.join(dir, "js/views/remote-model.js")).href);
  const power = await import(pathToFileURL(path.join(dir, "js/views/control-power.js")).href);
  // The hub version of state.js, over the raw configuration (its own module copy).
  const original = await import(pathToFileURL(path.join(REPO, "tools/webui-sim/public/js/state.js")).href);
  original.state.config = raw;

  const action = (a) => (a ? { deviceId: a.deviceId, command: a.command } : null);
  const keys = (map) => [...map].map(([k, e]) => [k, e.label, action(e.press), action(e.hold)]);
  const listed = original.activities().map((a) => String(a["Id-"]));
  assert.deepEqual(hub.activities().map((a) => String(a["Id-"])), listed, "activity order");
  let compared = 0;
  for (const id of listed) {
    assert.deepEqual(keys(model.activityKeys(rebuilt, id)), keys(model.activityKeys(raw, id)), `keys of ${id}`);
    assert.deepEqual(model.softButtons(rebuilt, id).map((b) => [b.label, action(b.action)]),
      model.softButtons(raw, id).map((b) => [b.label, action(b.action)]), `on-screen buttons of ${id}`);
    const a = hub.activityById(id);
    const o = original.activityById(id);
    assert.equal(hub.activityName(a), original.activityName(o));
    assert.equal(hub.activityTypeLabel(a), original.activityTypeLabel(o));
    assert.deepEqual(model.activityRoles(a), model.activityRoles(o), `roles of ${id}`);
    assert.equal(model.activityIconName(a), model.activityIconName(o));
    assert.deepEqual(model.deviceNamesFor(a, hub.devices()), model.deviceNamesFor(o, original.devices()));
    const fixes = (list) => list.map((f) => [f.device.id, f.roles, f.powerOn?.name ?? null, f.powerToggle?.name ?? null,
      f.inputName, f.inputCommand?.name ?? null]);
    assert.deepEqual(fixes(model.fixItDevices(a, hub.devices())), fixes(model.fixItDevices(o, original.devices())), `Fix it of ${id}`);
    compared += model.activityKeys(raw, id).size;
  }
  assert.ok(compared > 40, "the fixture maps keys");

  const fields = ["id", "name", "manufacturer", "model", "type", "typeLabel", "transport", "isBluetooth", "isMelodiousBt",
    "isAndroidTv", "isSwitch2", "isWii", "isWebOs", "isHa", "inputs"];
  const view = (d) => [...fields.map((f) => d[f]), d.commands.map((c) => [c.name, c.learned])];
  assert.deepEqual(hub.devices().map(view), original.devices().map(view), "devices, in the hub's order");
  for (const d of hub.devices()) {
    const o = original.deviceById(d.id);
    const pad = (map) => [...map].map(([k, e]) => [k, e.press.command]);
    assert.deepEqual(pad(model.deviceKeys(d)), pad(model.deviceKeys(o)), `device keys of ${d.name}`);
    assert.equal(model.deviceIconName(d), model.deviceIconName(o));
    const resolve = (dev) => {
      const r = power.resolveSkinPowerAction({ mode: "devices", currentActivityId: "-1", selectedDeviceId: dev.id,
        deviceCommands: dev.commands, deviceEntry: dev.entry });
      return [r.kind, r.command ?? null];
    };
    assert.deepEqual(resolve(d), resolve(o), `power key of ${d.name}`);
  }
  // Nothing of the raw configuration's secrets is rebuilt.
  const text = JSON.stringify(rebuilt);
  for (const absent of ["KeyCode", "Tokens", "BTAddress", "ControlPort", "Raw"]) assert.ok(!text.includes(absent), absent);
});

/* -- the shared state ------------------------------------------------------------------- */

test("confirmed activity and pending switch stay apart", () => {
  assert.equal(hub.state.configLoaded, true);
  assert.equal(hub.state.currentId, "-1");
  assert.equal(hub.state.reachable, true);
  latest().deliver({ type: "state", state: gatewayState({ id: "48113650", status: "starting" }) });
  assert.equal(hub.state.currentId, "-1", "starting is not running");
  assert.equal(hub.state.pendingId, "48113650");
  latest().deliver({ type: "state", state: gatewayState({ id: "48113650", status: "on" }) });
  assert.equal(hub.state.currentId, "48113650");
  assert.equal(hub.state.pendingId, "");
  // Another browser's switch through the gateway shows as pending here, not as running.
  latest().deliver({ type: "state", state: gatewayState({ id: "48113650", status: "on",
    transition: { targetId: "49051068", phase: "sent", since: 0 } }) });
  assert.equal(hub.state.currentId, "48113650");
  assert.equal(hub.state.pendingId, "49051068");
  latest().deliver({ type: "state", state: gatewayState() });
  assert.equal(hub.state.currentId, "-1");
});

test("an older catalog never replaces a newer one; a restarted gateway's snapshot does", () => {
  // Relative to the snapshot's own number (the dev gateway's count depends on what ran before).
  const base = catalog.catalogVersion;
  const v2 = { ...catalog, catalogVersion: base + 1, activities: catalog.activities.slice(1) };
  latest().deliver({ type: "catalog", catalog: v2 });
  const config2 = hub.state.config;
  assert.equal(hub.activities().length, catalog.activities.length - 1);
  latest().deliver({ type: "catalog", catalog: { ...catalog, catalogVersion: base } });
  assert.equal(hub.state.config, config2, "late, older catalog ignored");
  latest().deliver({ type: "catalog", catalog: { ...catalog, catalogVersion: base + 2 } });
  assert.equal(hub.activities().length, catalog.activities.length);
  assert.notEqual(hub.state.config, config2);
});

test("lost connection: last known state is labelled, nothing is queued or replayed, a new snapshot resyncs", async () => {
  const before = latest();
  const sentBefore = before.sent.length;
  const pending = api.irSend({ deviceId: "74521691", command: "Mute" });
  await waitUntil(() => before.ops("command.send").length > 0);
  before.drop();
  await assert.rejects(pending, (e) => e.data.code === "connection_lost" && e.data.outcome === "unknown");
  assert.equal(hub.state.reachable, false);
  assert.equal(hub.state.stateError.data.code, "offline");
  assert.equal(hub.state.currentId, "-1", "last known state kept");
  await assert.rejects(api.irSend({ deviceId: "74521691", command: "Mute" }),
    (e) => e.data.code === "offline" && e.data.outcome === "not_sent");
  await assert.rejects(hub.setRunning("48113650").then(() => { if (hub.state.runError) throw hub.state.runError; }),
    (e) => e.data.code === "offline");
  assert.equal(before.sent.length, sentBefore + 1, "refused requests were never sent");

  await waitUntil(() => FakeSocket.all.length >= 2 && latest() !== before, 3000);
  const next = latest();
  next.open();
  assert.equal(hub.state.reachable, false, "open is not yet synced");
  // A late frame of the old socket must not count.
  before.deliver({ type: "state", state: gatewayState({ id: "48113644", status: "on" }) });
  assert.equal(hub.state.currentId, "-1");
  // The gateway restarted: its catalog numbering began again at 1.
  next.deliver({ type: "hello", protocol: 1, clientId: "c2", gateway: { version: "t", startedAt: 2 },
    state: gatewayState({ id: "49051068", status: "on" }), catalog: { ...catalog, catalogVersion: 1 }, limits: LIMITS });
  assert.equal(hub.state.reachable, true);
  assert.equal(hub.state.stateError, null);
  assert.equal(hub.state.currentId, "49051068");
  assert.equal(hub.activities().length, catalog.activities.length);
  assert.equal(next.sent.filter((f) => f.op === "command.send" || f.op === "activity.start").length, 0, "no replay");
});

test("control requests are bounded by the gateway's maxInflight, without a queue", async () => {
  const socket = latest();
  const calls = Array.from({ length: 5 }, () => api.irSend({ deviceId: "74521691", command: "Mute" }));
  await assert.rejects(calls[4], (e) => e.data.code === "busy" && e.data.reason === "client_limit");
  assert.equal(socket.ops("command.send").length, 4);
  for (const frame of socket.ops("command.send")) socket.deliver({ type: "ack", id: frame.id, ok: true, result: {} });
  await Promise.all(calls.slice(0, 4));
});

test("refusals come back with the gateway's reason in words", async () => {
  const socket = latest();
  const call = api.irSend({ deviceId: "74521691", command: "Mute" });
  await waitUntil(() => socket.ops("command.send").length === 5);
  socket.deliver({ type: "ack", id: socket.ops("command.send")[4].id, ok: false,
    error: { code: "rate_limited", message: "x", scope: "client", retryAfterMs: 100 } });
  await assert.rejects(call, (e) => /too many presses/.test(e.message) && e.data.code === "rate_limited");
  // A Bluetooth device is refused here, without a request.
  const sent = socket.sent.length;
  await assert.rejects(api.irSend({ deviceId: "66690268", command: "Home" }), (e) => /Bluetooth/.test(e.message));
  await assert.rejects(api.irSend({ deviceId: "999", command: "X" }), (e) => e.data.code === "unknown_device");
  await assert.rejects(api.getActivityRestrictions(), (e) => e.status === 501);
  await assert.rejects(api.postHubForm("/ir/delete-device", {}), (e) => /Not available/.test(e.message));
  assert.equal(socket.sent.length, sent);
});

/* -- holds --------------------------------------------------------------------------------- */
// A repeat key's gesture starts with one discrete command.send; only a key
// still held past the repeat threshold (380 ms) becomes a hold.start
// (model-gesture.test.mjs covers the phases on a manual clock).

function holdSend(command) {
  return (status, holdId) => api.irSend({ deviceId: "74521691", command, status, holdId });
}

/** Start a gesture, answer its tap and wait (real time) for its promotion to hold.start. */
async function promoted(socket, command, onEnd) {
  const taps = socket.ops("command.send").length;
  const starts = socket.ops("hold.start").length;
  const stop = repeat.startRepeat(holdSend(command), { onEnd });
  await waitUntil(() => socket.ops("command.send").length === taps + 1);
  const tap = socket.ops("command.send")[taps];
  assert.equal(tap.command, command);
  socket.deliver({ type: "ack", id: tap.id, ok: true, result: {} });
  await waitUntil(() => socket.ops("hold.start").length === starts + 1);
  return { stop, start: socket.ops("hold.start")[starts] };
}

test("letting go before the hold.start answer releases at once with the same holdId", async () => {
  const socket = latest();
  const ended = [];
  const { stop, start } = await promoted(socket, "VolumeUp", (e, r) => ended.push(r));
  stop();
  await waitUntil(() => socket.ops("hold.release").length === 1);
  assert.equal(socket.ops("hold.release")[0].holdId, start.holdId);
  // The start is answered afterwards (the gateway cancelled the press): no renewal follows.
  socket.deliver({ type: "ack", id: start.id, ok: false, error: { code: "cancelled", outcome: "not_sent" } });
  await sleep(120);
  assert.equal(socket.ops("hold.renew").length, 0);
  assert.equal(repeat.activeHoldCount(), 0);
});

test("a running hold renews at the negotiated pace, one at a time, and ends with the gateway's hold.ended", async () => {
  const socket = latest();
  const ended = [];
  const { stop, start } = await promoted(socket, "VolumeDown", (e, r) => ended.push(r));
  socket.deliver({ type: "ack", id: start.id, ok: true, result: { holdId: start.holdId, confirmed: true } });
  // Renewals are answered promptly here; one never waits behind another.
  const answer = setInterval(() => {
    for (const f of socket.ops("hold.renew")) {
      if (!f.answered) {
        f.answered = true;
        socket.deliver({ type: "ack", id: f.id, ok: true, result: { leaseMs: 150 } });
      }
    }
  }, 5);
  await sleep(220);
  const renewals = socket.ops("hold.renew").length;
  assert.ok(renewals >= 4 && renewals <= 7, `renewals at ~40 ms: ${renewals}`);
  socket.deliver({ type: "hold.ended", holdId: start.holdId, reason: "superseded" });
  await sleep(100);
  clearInterval(answer);
  assert.deepEqual(ended, ["superseded"]);
  assert.ok(socket.ops("hold.renew").length <= renewals + 1, "no renewals after the end");
  stop();
});

test("a command that can't be held is sent once, and nothing renews or releases it", async () => {
  const socket = latest();
  const before = socket.sent.length;
  const stop = repeat.startRepeat(holdSend("PowerToggle"), {});
  await waitUntil(() => socket.sent.length === before + 1);
  const frame = socket.sent.at(-1);
  assert.equal(frame.op, "command.send");
  socket.deliver({ type: "ack", id: frame.id, ok: true, result: {} });
  // Held well past the repeat threshold: still that one tap.
  await sleep(600);
  stop();
  await sleep(20);
  assert.equal(socket.sent.length, before + 1);
});

test("releaseAllHolds lets go of a running hold", async () => {
  const socket = latest();
  const { start } = await promoted(socket, "ChannelUp");
  socket.deliver({ type: "ack", id: start.id, ok: true, result: {} });
  await sleep(10);
  assert.equal(repeat.activeHoldCount(), 1);
  repeat.releaseAllHolds();
  await waitUntil(() => socket.ops("hold.release").some((f) => f.holdId === start.holdId));
  assert.equal(repeat.activeHoldCount(), 0);
});
