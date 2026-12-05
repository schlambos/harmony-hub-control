// The browser model and transport (served files, run in node with a
// scripted WebSocket) for three cases the step-04 review found:
// 1. PowerOff and releases keep their own admission while ordinary
//    commands fill the gateway's maxInflight;
// 2. a reachable hub is not a current state: until the hub reports on its
//    current connection, what's shown is the last known state;
// 3. a hello without a catalog retires the previous gateway's catalog.

import assert from "node:assert/strict";
import path from "node:path";
import test from "node:test";
import { pathToFileURL } from "node:url";
import { AMP, FakeSocket, GATEWAY, LG_TV, MUSIC, SHIELD, SMART_TV, resetHub, sleep, stageFromGateway } from "./lib.mjs";

const latest = () => FakeSocket.all.at(-1);
const waitUntil = async (fn, ms = 3000) => {
  const end = Date.now() + ms;
  while (!fn()) {
    if (Date.now() > end) throw new Error("timed out");
    await sleep(5);
  }
};

function gatewayState({ id = "-1", status = "off", fresh = true, transition = null, hub = "online",
  config = "ready", configError = null, catalogVersion = 1 } = {}) {
  return {
    hub: { connection: hub, lastError: null, retryInMs: null },
    activity: { id, status, statusCode: { off: 0, starting: 1, on: 2, stopping: 3 }[status] ?? null, fresh, stateVersion: 1,
      updatedAt: 0, staleSince: fresh ? null : 1 },
    transition: { active: transition, last: null },
    config: { status: config, catalogVersion: config === "ready" ? catalogVersion : null, revision: "r", configVersion: 1,
      loadedAt: 0, error: configError },
    images: { version: "1-1", status: "supported" },
    ready: hub === "online" && config === "ready", notReady: [],
  };
}

const LIMITS = { maxMessageBytes: 16384, maxInflight: 4, commandRatePerSecond: 8, commandBurst: 8, commandMaxAgeMs: 250,
  holdRenewEveryMs: 40, holdLeaseMs: 150, holdMaxMs: 3000 };
const OLD_VERSION = 5;

let dir;
let catalog;
let oldCatalog;
let hub;
let api;
let repeat;
let gateway;
let client;

const ack = (socket, frame, result = {}) => socket.deliver({ type: "ack", id: frame.id, ok: true, result });
const actuations = (socket) => socket.sent.filter((f) => f.op === "command.send" || f.op === "activity.start" || f.op === "hold.start");

test.before(async () => {
  await resetHub();
  catalog = await (await fetch(`${GATEWAY}/api/catalog`)).json();
  // The gateway before the restart: a later catalog number, and its own icon for Smart TV.
  oldCatalog = structuredClone(catalog);
  oldCatalog.catalogVersion = OLD_VERSION;
  oldCatalog.activities.find((a) => a.id === SMART_TV).image = "old_smart_tv";
  dir = await stageFromGateway();
  globalThis.WebSocket = FakeSocket;
  globalThis.location = { protocol: "http:", host: "gateway.test" };
  const load = (p) => import(pathToFileURL(path.join(dir, p)).href);
  hub = await load("js/state.js");
  api = await load("js/api.js");
  repeat = await load("js/views/key-repeat.js");
  gateway = (await load("js/gateway/runtime.js")).gateway;
  client = await load("js/gateway/client.js");
  gateway.start();
  latest().open();
  latest().deliver({ type: "hello", protocol: 1, clientId: "c1", gateway: { version: "t", startedAt: 1 },
    state: gatewayState({ id: SMART_TV, status: "on", catalogVersion: OLD_VERSION }), catalog: oldCatalog, limits: LIMITS });
});

test.after(() => gateway.stop());

/* -- 1. admission in the transport itself ------------------------------------------------------ */

/** A client of its own on its own scripted sockets, outside the page's model. */
function ownClient() {
  const sockets = [];
  class Scripted extends FakeSocket {
    constructor(url) {
      super(url);
      FakeSocket.all.splice(FakeSocket.all.indexOf(this), 1); // not the page's socket
      sockets.push(this);
    }
  }
  const c = client.createGatewayClient({ url: () => "ws://gateway.test/ws", WebSocketImpl: Scripted, doc: null, win: null });
  c.start();
  const ws = sockets.at(-1);
  ws.open();
  ws.deliver({ type: "hello", protocol: 1, clientId: "x", gateway: { version: "t", startedAt: 9 }, state: gatewayState(),
    catalog: null, limits: LIMITS });
  return { c, ws };
}

const code = (expected, reason, outcome) => (e) => {
  assert.equal(e.code, expected);
  if (reason !== undefined) assert.equal(e.fields.reason, reason);
  if (outcome !== undefined) assert.equal(e.outcome, outcome);
  return true;
};

test("client: PowerOff goes out and gets its answer while ordinary commands fill maxInflight; ordinary overflow stays busy", async () => {
  const { c, ws } = ownClient();
  const send = () => c.request("command.send", { deviceId: LG_TV, command: "Mute" });
  const taps = [send(), send(), send(), send()];
  assert.equal(ws.ops("command.send").length, 4);
  await assert.rejects(send(), code("busy", "client_limit", "not_sent"));
  // An ordinary activity start is an ordinary command.
  await assert.rejects(c.request("activity.start", { activityId: SHIELD }), code("busy", "client_limit", "not_sent"));
  assert.equal(ws.ops("activity.start").length, 0);

  const off = c.request("activity.start", { activityId: "-1" });
  assert.equal(ws.ops("activity.start").length, 1, "PowerOff sent despite four waiting commands");
  assert.equal(ws.ops("activity.start")[0].activityId, "-1");
  // One PowerOff at a time: a second is refused locally, not sent, not queued.
  await assert.rejects(c.request("activity.start", { activityId: "-1" }), code("already_in_progress", "power_off_pending", "not_sent"));
  assert.equal(ws.ops("activity.start").length, 1);
  ack(ws, ws.ops("activity.start")[0], { activityId: "-1", accepted: true });
  assert.deepEqual(await off, { activityId: "-1", accepted: true });
  await assert.rejects(send(), code("busy", "client_limit", "not_sent"), "ordinary room is still full");
  assert.equal(ws.ops("command.send").length, 4);

  // A waiting PowerOff takes one of the browser's maxInflight slots, as on the gateway.
  ack(ws, ws.ops("command.send")[0]);
  await taps[0];
  const off2 = c.request("activity.start", { activityId: "-1" });
  assert.equal(ws.ops("activity.start").length, 2);
  await assert.rejects(send(), code("busy", "client_limit", "not_sent"));
  ws.deliver({ type: "ack", id: ws.ops("activity.start")[1].id, ok: false, error: { code: "already_in_progress", message: "x" } });
  await assert.rejects(off2, code("already_in_progress"));
  const fifth = send();
  assert.equal(ws.ops("command.send").length, 5);

  // Written but unanswered when the socket goes: "may have been sent", and nothing is sent again.
  const off3 = c.request("activity.start", { activityId: "-1" });
  ws.drop();
  for (const p of [...taps.slice(1), fifth, off3]) await assert.rejects(p, code("connection_lost", undefined, "unknown"));
  assert.equal(ws.ops("activity.start").length, 3);
  c.stop();
});

test("client: a release goes out while ordinary commands and reads fill their bounds; releases have a bound of their own", async () => {
  const { c, ws } = ownClient();
  const taps = Array.from({ length: 4 }, () => c.request("command.send", { deviceId: LG_TV, command: "Mute" }));
  const reads = Array.from({ length: 32 }, () => c.request("state.get"));
  assert.equal(ws.ops("state.get").length, 32);
  await assert.rejects(c.request("hold.renew", { holdId: "h0" }), code("busy", "client_limit", "not_sent"));
  await assert.rejects(c.request("hold.start", { holdId: "h0", deviceId: LG_TV, command: "VolumeUp" }), code("busy", "client_limit"));

  const releases = Array.from({ length: 16 }, (_, i) => c.request("hold.release", { holdId: `h${i}` }));
  assert.equal(ws.ops("hold.release").length, 16, "releases are not held back by ordinary pressure");
  await assert.rejects(c.request("hold.release", { holdId: "h16" }), code("busy", "client_limit", "not_sent"), "bounded");
  ack(ws, ws.ops("hold.release")[0]);
  await releases[0];
  const next = c.request("hold.release", { holdId: "h16" });
  assert.equal(ws.ops("hold.release").length, 17);

  ws.drop();
  for (const p of [...taps, ...releases.slice(1), next]) await assert.rejects(p, code("connection_lost", undefined, "unknown"));
  for (const p of reads) await assert.rejects(p, code("connection_lost", undefined, null));
  c.stop();
});

/* -- 2. reachable is not current ---------------------------------------------------------------- */

function snapshot() {
  const s = hub.state;
  return { currentId: s.currentId, confirmedId: s.confirmedId, pendingId: s.pendingId, reachable: s.reachable,
    hubConnected: s.hubConnected, stateFresh: s.stateFresh, error: s.stateError?.data?.code ?? null };
}

test("a fresh running activity is confirmed; offline and a reconnected hub without a fresh report show it as last known only", () => {
  const ws = latest();
  assert.deepEqual(snapshot(), { currentId: SMART_TV, confirmedId: SMART_TV, pendingId: "", reachable: true, hubConnected: true,
    stateFresh: true, error: null });

  ws.deliver({ type: "state", state: gatewayState({ id: SMART_TV, status: "on", fresh: false, hub: "offline", catalogVersion: OLD_VERSION }) });
  assert.deepEqual(snapshot(), { currentId: SMART_TV, confirmedId: "", pendingId: "", reachable: false, hubConnected: false,
    stateFresh: false, error: "hub_offline" });

  // The hub is back, but hasn't reported on this connection: connected, not current, nothing invented.
  ws.deliver({ type: "state", state: gatewayState({ id: SMART_TV, status: "on", fresh: false, catalogVersion: OLD_VERSION }) });
  assert.deepEqual(snapshot(), { currentId: SMART_TV, confirmedId: "", pendingId: "", reachable: false, hubConnected: true,
    stateFresh: false, error: "state_syncing" });
  assert.match(hub.state.stateError.message, /last known state/);
  // A stale "starting" is not shown as a switch in progress.
  ws.deliver({ type: "state", state: gatewayState({ id: MUSIC, status: "starting", fresh: false, catalogVersion: OLD_VERSION }) });
  assert.equal(hub.state.pendingId, "");
  assert.equal(hub.state.currentId, SMART_TV);

  // The fresh report, with another activity: current again.
  ws.deliver({ type: "state", state: gatewayState({ id: MUSIC, status: "on", catalogVersion: OLD_VERSION }) });
  assert.deepEqual(snapshot(), { currentId: MUSIC, confirmedId: MUSIC, pendingId: "", reachable: true, hubConnected: true,
    stateFresh: true, error: null });
});

function holdSend(command) {
  return (status, holdId) => api.irSend({ deviceId: LG_TV, command, status, holdId });
}

/** A held repeat key: its one tap answered, then (380 ms on) its promotion to hold.start. */
async function holdKey(ws, command) {
  const taps = ws.ops("command.send").length;
  const stop = repeat.startRepeat(holdSend(command), {});
  await waitUntil(() => ws.ops("command.send").length === taps + 1);
  ack(ws, ws.ops("command.send")[taps]);
  await waitUntil(() => ws.ops("hold.start").length === 1);
  return { stop, start: ws.ops("hold.start")[0] };
}

test("while the hub's state is synchronizing, PowerOff and a release still go out past full ordinary room; nothing is replayed", async () => {
  const ws = latest();
  // A running hold, then the hub reconnects without a fresh report yet.
  const { stop, start } = await holdKey(ws, "VolumeUp");
  ack(ws, start, { holdId: start.holdId, confirmed: true });
  await sleep(10);
  ws.deliver({ type: "state", state: gatewayState({ id: MUSIC, status: "on", fresh: false, catalogVersion: OLD_VERSION }) });
  assert.equal(hub.state.stateFresh, false);

  // Ordinary taps fill maxInflight and reads fill the other room (an unanswered renewal shares it;
  // the reads over the bound are refused as not sent).
  const tapsBefore = ws.ops("command.send").length;
  const taps = Array.from({ length: 4 }, () => api.irSend({ deviceId: LG_TV, command: "Mute" }));
  await waitUntil(() => ws.ops("command.send").length === tapsBefore + 4);
  const reads = Array.from({ length: 32 }, () => api.getState().catch((e) => e));
  await assert.rejects(api.getState(), (e) => e.data.code === "busy" && e.data.outcome === "not_sent");
  await assert.rejects(api.irSend({ deviceId: LG_TV, command: "Mute" }), (e) => e.data.code === "busy" && e.data.outcome === "not_sent");
  await assert.rejects(hub.setRunning(SHIELD).then(() => { if (hub.state.runError) throw hub.state.runError; }),
    (e) => e.data.code === "busy" && e.data.reason === "client_limit");

  // The key is let go: its release goes out at once, with the same holdId.
  stop();
  await waitUntil(() => ws.ops("hold.release").length === 1);
  assert.equal(ws.ops("hold.release")[0].holdId, start.holdId);

  // The web app's turn-off (Activities "Turn off", the Remote's power key): setRunning("-1").
  const off = hub.setRunning("-1");
  await waitUntil(() => ws.ops("activity.start").length === 1);
  assert.equal(ws.ops("activity.start")[0].activityId, "-1");
  assert.equal(hub.state.pendingId, "-1", "this page's PowerOff shows as pending");
  ack(ws, ws.ops("activity.start")[0], { activityId: "-1", accepted: true, confirmed: false });
  await off;
  assert.equal(hub.state.runError, null);
  await assert.rejects(api.irSend({ deviceId: LG_TV, command: "Mute" }), (e) => e.data.code === "busy", "ordinary overflow still busy");

  // The socket goes with the taps unanswered: each "may have been sent"; the new socket sends nothing by itself.
  const sentBefore = actuations(ws).length;
  ws.drop();
  for (const t of taps) await assert.rejects(t, (e) => e.data.code === "connection_lost" && e.data.outcome === "unknown");
  await Promise.all(reads);
  assert.equal(actuations(ws).length, sentBefore);
  await waitUntil(() => latest() !== ws);
  assert.equal(repeat.activeHoldCount(), 0);
});

test("a stale snapshot in a hello is the last known state, not live, until the fresh report", async () => {
  const ws = latest();
  ws.open();
  assert.equal(hub.state.reachable, false);
  ws.deliver({ type: "hello", protocol: 1, clientId: "c2", gateway: { version: "t", startedAt: 1 },
    state: gatewayState({ id: MUSIC, status: "on", fresh: false, catalogVersion: OLD_VERSION }), catalog: oldCatalog, limits: LIMITS });
  assert.equal(gateway.status.live, true, "the socket is live");
  assert.deepEqual(snapshot(), { currentId: MUSIC, confirmedId: "", pendingId: "", reachable: false, hubConnected: true,
    stateFresh: false, error: "state_syncing" });
  ws.deliver({ type: "state", state: gatewayState({ id: SMART_TV, status: "on", catalogVersion: OLD_VERSION }) });
  assert.deepEqual(snapshot(), { currentId: SMART_TV, confirmedId: SMART_TV, pendingId: "", reachable: true, hubConnected: true,
    stateFresh: true, error: null });
  assert.equal(actuations(ws).length, 0, "nothing replayed on the new socket");
});

/* -- 3. a hello without a catalog -------------------------------------------------------------- */

test("a restarted gateway's hello without a catalog retires the old one; its own catalog and state restore the controls", async () => {
  const old = latest();
  assert.equal(hub.activityImageName(SMART_TV), "old_smart_tv");
  assert.ok(hub.deviceById(AMP));
  // A running hold on the old gateway ends with its socket.
  const { start } = await holdKey(old, "VolumeDown");
  ack(old, start);
  await sleep(10);
  assert.equal(repeat.activeHoldCount(), 1);
  old.drop();
  assert.equal(repeat.activeHoldCount(), 0);
  await waitUntil(() => latest() !== old);
  const ws = latest();
  ws.open();
  ws.deliver({ type: "hello", protocol: 1, clientId: "c3", gateway: { version: "t", startedAt: 2 },
    state: gatewayState({ id: "", status: "unknown", fresh: false, hub: "connecting", config: "loading" }), catalog: null, limits: LIMITS });

  // Nothing of the old gateway's catalog is active.
  assert.equal(hub.state.config, null);
  assert.equal(hub.state.configLoaded, false, "the views show their loading page");
  assert.equal(hub.state.configError, null);
  assert.deepEqual(hub.activities(), []);
  assert.deepEqual(hub.devices(), []);
  assert.equal(hub.activityById(SMART_TV), null);
  assert.equal(hub.deviceById(LG_TV), null);
  assert.deepEqual(hub.buttonMapsForActivity(SMART_TV), []);
  assert.equal(hub.activityImageName(SMART_TV), "", "the old icon is retired");
  assert.equal(hub.gatewayInfo.catalogVersion, null);
  assert.equal(hub.state.reachable, false);
  assert.equal(hub.state.confirmedId, "");
  assert.equal(hub.state.pendingId, "");
  // The old command mapping is gone: a key is refused here, without a request.
  await assert.rejects(api.irSend({ deviceId: LG_TV, command: "Mute" }), (e) => e.data.code === "unknown_device");
  assert.equal(ws.sent.length, 0);
  // A late frame of the replaced socket changes nothing.
  old.deliver({ type: "catalog", catalog: { ...oldCatalog, catalogVersion: OLD_VERSION + 1 } });
  old.deliver({ type: "state", state: gatewayState({ id: SMART_TV, status: "on", catalogVersion: OLD_VERSION + 1 }) });
  assert.equal(hub.state.config, null);
  assert.equal(hub.state.confirmedId, "");

  // The new gateway's catalog: numbering began again, Smart TV and the amplifier are gone, LG TV renamed.
  const next = structuredClone(catalog);
  next.catalogVersion = 1;
  next.activities = next.activities.filter((a) => a.id !== SMART_TV);
  next.devices = next.devices.filter((d) => d.id !== AMP);
  next.devices.find((d) => d.id === LG_TV).name = "Living room TV";
  ws.deliver({ type: "catalog", catalog: next });
  assert.equal(hub.state.configLoaded, true);
  assert.equal(hub.gatewayInfo.catalogVersion, 1);
  assert.deepEqual(hub.activities().map((a) => String(a["Id-"])).sort(), next.activities.map((a) => a.id).sort());
  assert.equal(hub.activityById(SMART_TV), null);
  assert.equal(hub.deviceById(AMP), null);
  assert.equal(hub.deviceName(LG_TV), "Living room TV");
  assert.equal(hub.activityImageName(SMART_TV), "");
  await assert.rejects(api.irSend({ deviceId: AMP, command: "Mute" }), (e) => e.data.code === "unknown_device");
  assert.equal(ws.sent.length, 0);
  // Still not current until the new gateway has the hub's report.
  ws.deliver({ type: "state", state: gatewayState({ id: "", status: "unknown", fresh: false }) });
  assert.equal(hub.state.reachable, false);
  assert.equal(hub.state.stateError.data.code, "state_syncing");
  ws.deliver({ type: "state", state: gatewayState({ id: MUSIC, status: "on" }) });
  assert.equal(hub.state.currentId, MUSIC);
  assert.equal(hub.state.confirmedId, MUSIC);
  assert.equal(hub.state.reachable, true);
  // The controls are the new catalog's: a key on LG TV goes out.
  const tap = api.irSend({ deviceId: LG_TV, command: "Mute" });
  await waitUntil(() => ws.ops("command.send").length === 1);
  ack(ws, ws.ops("command.send")[0]);
  await tap;
  // An icon the new catalog names comes back under its new name.
  const withIcon = { ...structuredClone(next), catalogVersion: 2 };
  withIcon.activities.find((a) => a.id === MUSIC).image = "music_new";
  ws.deliver({ type: "catalog", catalog: withIcon });
  assert.equal(hub.activityImageName(MUSIC), "music_new");
});

test("a restarted gateway whose configuration never loads shows its error, not the previous controls", async () => {
  const old = latest();
  old.drop();
  await waitUntil(() => latest() !== old);
  const ws = latest();
  ws.open();
  const error = { code: "hub_http_error", message: "The hub's setup couldn't be read (HTTP 500)" };
  ws.deliver({ type: "hello", protocol: 1, clientId: "c4", gateway: { version: "t", startedAt: 3 },
    state: gatewayState({ id: MUSIC, status: "on", config: "error", configError: error }), catalog: null, limits: LIMITS });
  await hub.ensureConfig();
  assert.equal(hub.state.config, null);
  assert.equal(hub.state.configLoaded, true);
  assert.equal(hub.state.configError.message, error.message, "the error page, with the gateway's reason");
  assert.deepEqual(hub.activities(), []);
  assert.deepEqual(hub.devices(), []);
  assert.equal(hub.activityImageName(MUSIC), "");
  await assert.rejects(api.irSend({ deviceId: LG_TV, command: "Mute" }), (e) => e.data.code === "unknown_device");
  // The error stays an error: later state events don't bring old controls back.
  ws.deliver({ type: "state", state: gatewayState({ id: MUSIC, status: "on", config: "error", configError: error }) });
  assert.equal(hub.state.configError.message, error.message);
  assert.deepEqual(hub.devices(), []);
  assert.equal(ws.sent.length, 0);
  // When it does load, the error page gives way to the catalog.
  ws.deliver({ type: "catalog", catalog: { ...catalog, catalogVersion: 1 } });
  assert.equal(hub.state.configError, null);
  assert.ok(hub.deviceById(LG_TV));
});
