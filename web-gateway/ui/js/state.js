/* The shared browser state, served at js/state.js in place of the hub
   version (tools/webui-sim/public/js/state.js). The views import it as
   `hub` and read the same fields and helpers.

   One model per page, fed by the page's one gateway socket whatever view
   is on screen: the hello snapshot (state, catalog and Home Assistant
   state), then state, catalog and haState events in the order the gateway
   sent them. Hidden views stay current because they read this model when
   they are shown; nothing here asks the hub for anything when a view
   opens. There is no polling: the gateway pushes every change it sees.

   Fields, as the views know them:
   - config: the catalog in the shape of the hub's configuration
     (gateway/config-shape.js), rebuilt once per catalog; null while the
     gateway that sent the last hello has none (it is still loading the
     hub's setup, or couldn't): an older gateway's catalog is never kept
     as the active one;
   - currentId: the activity the views show as on ("-1" everything off,
     "" unknown): the hub's confirmed activity while stateFresh is true,
     otherwise the last one the hub reported (kept, never replaced by an
     invented "off"); a start that is only requested or still switching
     never shows here;
   - pendingId: what is being switched to: this page's request until the
     gateway answers, then the gateway's tracked switch or the hub's own
     starting/stopping (only from a fresh report), whoever made it;
   - reachable: as in the hub version, what's shown is current: the
     gateway socket carries a current snapshot, the hub is connected and
     has reported its state on this connection (hubConnected and
     stateFresh); stateError says why what's shown may be old.

   Fields the gateway adds, so that a reachable hub and a current state
   are not confused:
   - hubConnected: transport only: the gateway socket is live and the
     gateway is connected to the hub;
   - stateFresh: the hub's activity state was reported on its current
     connection (the gateway's activity.fresh), over a live socket;
   - confirmedId: currentId while stateFresh, else "" (nothing confirmed).

   - haState: the hub's Home Assistant device state as the gateway passes
     it on ({version, stale, states}, each state keyed "device:<id>", the
     haKey this model gives that device), or null when there is none (no
     Home Assistant device, a hub without live state, an older gateway).
     While the socket isn't live it is kept but marked stale, so the views
     show "State unknown" rather than an old state as current. */

import { ApiError, describeGatewayError, getState, reloadCatalog, runActivity, useCatalog } from "./api.js";
import { gateway } from "./gateway/runtime.js";
import { configFromCatalog } from "./gateway/config-shape.js";
import { inputNames } from "./views/device-settings-model.js";
import { describeHaDeviceState } from "./views/remote-model.js";

export const state = {
  config: null,
  configError: null,
  configLoaded: false,
  currentId: "",
  confirmedId: "",
  stateError: null,
  reachable: true,
  hubConnected: false,
  stateFresh: false,
  pendingId: "",
  runError: null,
  haState: null,
  haStateVersion: 0,
};

/** What the gateway said last, for the shell's banner and settings page. */
export const gatewayInfo = {
  live: false,
  socket: "connecting",
  hub: "connecting",
  configStatus: "loading",
  configError: null,
  catalogVersion: null,
  revision: null,
  limits: null,
  gateway: null,
  images: null, // {version, status}: the activity icons' current generation (gateway/images.js)
};

const subscribers = new Set();
let catalog = null;
let catalogOwner = null; // the gateway instance (startedAt) that issued it
let gatewayState = null;
let intent = ""; // this page's start, until the gateway answers it
let gatewayHaState = null; // the gateway's last haState envelope
let reloading = null;

export function subscribe(fn) {
  subscribers.add(fn);
  return () => subscribers.delete(fn);
}

function emit() {
  for (const fn of subscribers) fn(state);
}

/* -- catalog --------------------------------------------------------------------- */

const TRANSPORT_IR = 1;
const TRANSPORT_BLUETOOTH = 32;
const TRANSPORT_IP = 64;

let derived = null; // memo per config: the lists and lookups the views ask for
let imageNames = new Map(); // activity id -> the stored name of its own icon

function setCatalog(next) {
  catalog = next;
  useCatalog(next);
  imageNames = new Map((next.activities ?? []).filter((a) => a.image).map((a) => [String(a.id), String(a.image)]));
  state.config = configFromCatalog(next);
  state.configLoaded = true;
  state.configError = null;
  derived = null;
}

/* A hello without a catalog: the gateway that sent it has none (yet).
   Whatever came before is retired at once: the command lookups, the icon
   names, the derived lists and the configuration the views draw from. The
   views show their loading page (or the load error) until this gateway's
   catalog arrives; the shell's holds are let go by its catalog watch. */
function retireCatalog() {
  catalog = null;
  useCatalog(null);
  imageNames = new Map();
  state.config = null;
  state.configLoaded = false;
  state.configError = null;
  derived = null;
}

/* A catalog is applied when it is newer than the one shown, or comes in a
   hello (a complete snapshot, which may come from a restarted gateway
   whose numbering began again). */
function applyCatalog(next, { snapshot = false, owner = null } = {}) {
  if (!next || typeof next !== "object") return false;
  const sameOwner = owner === null || owner === catalogOwner;
  if (!snapshot && catalog && sameOwner && Number(next.catalogVersion) <= Number(catalog.catalogVersion)) return false;
  if (owner !== null) catalogOwner = owner;
  setCatalog(next);
  return true;
}

function memo() {
  if (derived && derived.config === state.config) return derived;
  const config = state.config;
  const activities = [...(config?.activityList?.Activities ?? [])]
    .sort((a, b) => (a.ActivityOrder ?? 0) - (b.ActivityOrder ?? 0));
  const devices = (config?.deviceList?.DevicesWithFeatures ?? []).map(viewDevice);
  derived = {
    config,
    activities,
    activityById: new Map(activities.map((a) => [String(a["Id-"]), a])),
    devices,
    deviceById: new Map(devices.map((d) => [d.id, d])),
  };
  return derived;
}

/* One device as the views use it (the hub version's devices() fields). The
   gateway knows no IR codes or raw timings, so those stay empty. */
function viewDevice(entry) {
  const device = entry.Device ?? {};
  // Device.Transport is a bitmask (1 IR, 32 Bluetooth, 64 IP); missing means IR.
  const bits = device.Transport === undefined ? TRANSPORT_IR : device.Transport;
  const autoId = String(device.AutoDetectedDevice?.Id ?? "");
  const hubBt = autoId.startsWith("melodious-bt-");
  const androidTv = autoId.startsWith("melodious-androidtv-");
  const switch2 = autoId.startsWith("melodious-switch2-");
  const webOs = autoId.startsWith("melodious-webos-");
  const wol = autoId.startsWith("melodious-wol-");
  const hubIp = hubBt || androidTv || switch2 || webOs || wol;
  const manufacturer = device.Manufacturer ?? "";
  // Home Assistant devices carry the hub's tag, or a Home Assistant
  // manufacturer; the IP bit says nothing about it (a Roku has 64 too).
  // As upstream PR #286 reads them.
  const isHa = autoId.startsWith("melodious-ha-") || (!hubIp && manufacturer.toLowerCase().includes("home assistant"));
  // Like the hub version, no `transport`: since upstream #312 nothing reads
  // it (remote-model.js finds Home Assistant by its tag or manufacturer).
  // transportBits keeps the hub's whole mask.
  return {
    id: String(device["Id-"]),
    name: device.Name || `Device ${device["Id-"]}`,
    manufacturer,
    model: device.Model ?? "",
    type: device.DeviceType ?? "",
    typeLabel: device.DeviceTypeDisplayName || device.DeviceType || "",
    transportBits: bits,
    isBluetooth: (bits & TRANSPORT_BLUETOOTH) !== 0 || hubBt,
    isMelodiousBt: hubBt,
    isAndroidTv: androidTv,
    isSwitch2: switch2,
    isWol: wol,
    isWebOs: webOs,
    isHa,
    // Any other IP device: stock network control (a Sony TV, a Roku …).
    isNetwork: !isHa && !hubIp && (bits & TRANSPORT_IP) !== 0,
    // The gateway keys a Home Assistant device's live state by the hub
    // device ("device:<id>"); its Home Assistant key never reaches the page.
    haKey: isHa ? `device:${String(device["Id-"])}` : null,
    entry,
    inputs: inputNames(entry),
    commands: (entry.Commands ?? []).map((c) => ({
      name: c.Name,
      functionId: undefined,
      keyCode: undefined,
      learned: Boolean(c.IsLearned),
      raw: false,
      rawData: "",
      protocolId: 0,
    })),
  };
}

/* -- state ----------------------------------------------------------------------- */

function derive() {
  const status = gateway.status;
  const s = gatewayState;
  gatewayInfo.live = status.live;
  gatewayInfo.socket = status.connection;
  gatewayInfo.gateway = status.gateway;
  gatewayInfo.limits = gateway.limits;
  gatewayInfo.hub = s?.hub?.connection ?? "connecting";
  gatewayInfo.configStatus = s?.config?.status ?? "loading";
  gatewayInfo.configError = s?.config?.error ?? null;
  gatewayInfo.catalogVersion = catalog?.catalogVersion ?? null;
  gatewayInfo.revision = catalog?.revision ?? null;
  gatewayInfo.images = s?.images ?? null;

  // Home Assistant state: as current as the socket that carried it.
  if (!gatewayHaState) state.haState = null;
  else state.haState = status.live || gatewayHaState.stale ? gatewayHaState : { ...gatewayHaState, stale: true };
  state.haStateVersion = state.haState?.version ?? 0;

  if (!state.config) {
    // Nothing to show yet: a load error is an error page, anything else loads.
    const failed = status.live && s?.config?.status === "error" && !reloading;
    state.configLoaded = failed;
    state.configError = failed
      ? new ApiError(s.config.error?.message || "The hub's setup couldn't be loaded.", 503, { code: s.config.error?.code })
      : null;
  }

  const activity = s?.activity;
  const fresh = activity?.fresh === true;
  if (activity) {
    if (activity.status === "on" && activity.id) state.currentId = String(activity.id);
    else if (activity.status === "off") state.currentId = "-1";
    // Never reported over any connection: unknown. A stale report keeps the last known one.
    else if (activity.status === "unknown" && fresh) state.currentId = "";
    // starting / stopping: the last confirmed activity stays; pendingId shows the switch.
  }
  const switching = s?.transition?.active?.targetId;
  // The hub's own starting/stopping counts only when reported on its current connection.
  const hubSwitch = !fresh ? "" : activity?.status === "starting" ? activity.id : activity?.status === "stopping" ? "-1" : "";
  state.pendingId = intent || (switching != null ? String(switching) : "") || (hubSwitch ? String(hubSwitch) : "");

  // Transport and freshness apart: an open socket and a connected hub
  // don't make an old report current.
  const hubOnline = gatewayInfo.hub === "online";
  state.hubConnected = status.live && hubOnline;
  state.stateFresh = state.hubConnected && fresh;
  state.confirmedId = state.stateFresh ? state.currentId : "";
  state.reachable = state.stateFresh;
  if (!status.live && s) {
    state.stateError = new ApiError("the gateway isn't connected, so this is the last known state", 0, { code: "offline" });
  } else if (s && !hubOnline) {
    state.stateError = new ApiError("the hub isn't connected, so this is the last known state", 0, { code: "hub_offline" });
  } else if (s && !fresh) {
    state.stateError = new ApiError("the hub hasn't reported its current state on this connection yet, so this is the last known state",
      0, { code: "state_syncing" });
  } else {
    state.stateError = null;
  }
}

gateway.subscribe((event) => {
  if (event.type === "hello") {
    // The complete snapshot of the gateway this socket reached: what it
    // doesn't carry is not kept from before as if it were current.
    const frame = event.frame;
    const owner = frame.gateway?.startedAt ?? null;
    if (frame.catalog) applyCatalog(frame.catalog, { snapshot: true, owner });
    else {
      catalogOwner = owner;
      retireCatalog();
    }
    gatewayState = frame.state ?? null;
    gatewayHaState = haEnvelope(frame.haState);
    // Every request of the previous socket has already been answered or
    // failed (as not sent or unknown); none is carried over or replayed.
    intent = "";
    state.runError = null;
  } else if (event.type === "state") {
    gatewayState = event.frame.state ?? gatewayState;
  } else if (event.type === "catalog") {
    applyCatalog(event.frame.catalog);
  } else if (event.type === "haState") {
    gatewayHaState = haEnvelope(event.frame.haState);
  } else if (event.type !== "status" && event.type !== "disconnected") {
    return;
  }
  derive();
  emit();
});

/* The envelope as remote-model.js reads it (the hub version's
   pollHaState shape), or null. */
function haEnvelope(raw) {
  if (!raw || typeof raw !== "object" || !Array.isArray(raw.states)) return null;
  return { version: Number(raw.version ?? 0), stale: Boolean(raw.stale), states: raw.states };
}

/** The stored name of an activity's own icon on the hub, or "" (it shows its symbol). */
export function activityImageName(id) {
  return imageNames.get(String(id)) ?? "";
}

/* -- what the views call ---------------------------------------------------------- */

/** Resolves once something can be shown (the setup, or why it can't be). */
export function ensureConfig() {
  if (state.configLoaded) return Promise.resolve(state);
  return new Promise((resolve) => {
    const off = subscribe(() => {
      if (!state.configLoaded) return;
      off();
      resolve(state);
    });
  });
}

/** "Try again": the explicit, single-flight catalog reload. The catalog
    itself arrives as an event; a page without one shows the spinner meanwhile. */
export async function reloadConfig() {
  if (reloading) return reloading;
  if (!state.config) {
    state.configLoaded = false;
    state.configError = null;
  }
  reloading = (async () => {
    emit();
    try {
      await reloadCatalog();
    } catch (error) {
      if (!state.config) {
        state.configLoaded = true;
        state.configError = error;
      }
    } finally {
      reloading = null;
      derive();
      emit();
    }
    return state;
  })();
  return reloading;
}

/* The setup editors refresh the hub's configuration after a change; the
   gateway pushes catalog changes itself, so these just answer with it. */
export function refreshConfig() {
  return Promise.resolve(state);
}

export function ensureFreshConfig() {
  return state.config ? Promise.resolve(state) : ensureConfig();
}

/** Ask the gateway (not the hub) for its current state. */
export async function refreshState() {
  try {
    const result = await getState();
    if (result?.state) {
      gatewayState = result.state;
      derive();
    }
  } catch (_) {
    // stateError already says the connection is down.
  }
  emit();
  return state;
}

/** The banner's retry: reconnect when the socket is down, else re-read. */
export function pollStateDigest() {
  if (!gateway.status.live) {
    gateway.reconnectNow();
    return Promise.resolve(false);
  }
  return refreshState().then(() => true);
}

/* The gateway pushes Home Assistant state as it changes: nothing to ask for. */
export function pollHaState() {
  return Promise.resolve(false);
}

export function haDeviceState(deviceOrId) {
  const device = typeof deviceOrId === "object" && deviceOrId ? deviceOrId : deviceById(deviceOrId);
  // Missing or stale state shows as "State unknown", never as a guess.
  return device ? describeHaDeviceState(device, state.haState) : null;
}

export function startStatePolling() {}

export function stopStatePolling() {}

/* Start an activity ("-1" turns everything off). pendingId shows this
   request until the gateway answers; from then on the gateway's tracked
   switch carries it until the hub confirms. A refusal lands in runError. */
export async function setRunning(id) {
  const target = String(id);
  intent = target;
  state.runError = null;
  derive();
  emit();
  try {
    await runActivity(target);
  } catch (error) {
    state.runError = error;
  } finally {
    if (intent === target) intent = "";
    derive();
    emit();
  }
  return state;
}

export function activities() {
  return memo().activities;
}

export function activityById(id) {
  return memo().activityById.get(String(id)) ?? null;
}

export function activityName(activity) {
  if (!activity) return "Unknown activity";
  return activity.Name || activity.ActivityDisplayName || `Activity ${activity["Id-"]}`;
}

const ACTIVITY_TYPE_LABELS = {
  1: "Watch TV",
  2: "Watch a movie",
  3: "Play a game",
  4: "Listen to music",
};

export function activityTypeLabel(activity) {
  return ACTIVITY_TYPE_LABELS[activity?.Type] ?? "Activity";
}

export function devices() {
  return memo().devices;
}

export function deviceById(id) {
  return memo().deviceById.get(String(id)) ?? null;
}

export function deviceName(id) {
  return deviceById(id)?.name ?? `Device ${id}`;
}

export function buttonMapsForActivity(id) {
  const maps = state.config?.mapList?.ButtonMaps ?? [];
  return maps.filter((m) => String(m["ActivityId-"]) === String(id));
}

export function counts() {
  return {
    activities: activities().length,
    devices: devices().length,
    buttonMaps: (state.config?.mapList?.ButtonMaps ?? []).length,
    revision: state.config?.revision ?? "—",
  };
}

export { describeGatewayError };
