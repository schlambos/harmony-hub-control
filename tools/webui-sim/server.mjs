#!/usr/bin/env node
// SIMULATED HUB — no live device
//
// Zero-dependency mock of the harmony-hub-control local web API for offline
// UI development. Binds 127.0.0.1 only and never opens outbound connections.
//
// Run:  node tools/webui-sim/server.mjs
// Then: http://127.0.0.1:8787

import http from "node:http";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import crypto from "node:crypto";
import {
  applyDeviceSettings,
  commandNames,
  inputsInUse,
  isIrDevice,
  validateDeviceSettings,
} from "./public/js/views/device-settings-model.js";
import { LIMITS, isSafeLabel } from "./public/js/views/ir-model.js";
import { MAX_ACTIVITIES, isRestrictableId, normalizeWindows, restrictedAt } from "./public/js/views/restrictions-model.js";
import { validateStatic } from "./public/js/views/ethernet-model.js";
import { IMPORT_LABELS, MAX_IMPORT_BODY, describeRestore, rawImportTarget, validateImportPayload } from "./public/js/views/backup-model.js";
import { isPairingHost, pairingKindOf } from "./public/js/views/pairing-model.js";
import { SCREEN_SKIN_IDS } from "./public/js/views/remotes-model.js";
import { MAX_SLOTS, parseProfile, slotCommand, slotOf } from "./public/js/views/androidtv-inputs-model.js";
import {
  buildSwitch2WakePayload,
  isSwitch2Entry,
  normalizeMac as normalizeSwitch2Mac,
  normalizePid as normalizeSwitch2Pid,
  switch2ConfigOf,
  switch2IdOf,
  switch2NameProblem,
} from "./public/js/views/switch2-model.js";
import {
  isWolEntry,
  wolConfigOf,
  wolIdOf,
  wolNameProblem,
} from "./public/js/views/wol-model.js";
import {
  isWebOsEntry,
  makeWebOsId,
  normalizeWebOsHost,
  normalizeWebOsMac,
  webOsIdOf,
  webOsNameProblem,
} from "./public/js/views/webos-model.js";
import {
  isRokuEntry,
  makeRokuId,
  normalizeRokuHost,
  normalizeRokuMac,
  rokuIdOf,
  rokuNameProblem,
} from "./public/js/views/roku-model.js";
import { handlePluginApi, resetPluginSim } from "./plugin-sim.mjs";

const SIM_DIR = path.dirname(fileURLToPath(import.meta.url));
const PUBLIC_DIR = path.join(SIM_DIR, "public");
const FIXTURE_PATH = path.join(SIM_DIR, "fixtures", "activity-config.json");
const FIXTURE_DIR = path.join(SIM_DIR, "fixtures");
const HOST = "127.0.0.1";
const PORT = Number(process.env.PORT || 8787);
const MAX_BODY = 64 * 1024 * 1024;
const EVENT_LOG_LIMIT = 50;

// The shell's own absolute asset routes have no sim alias: the sim serves
// the ES modules. (/assets/activity-ui.* is the hub's legacy page's only.)
const ASSET_ALIASES = {};

const MIME = {
  ".html": "text/html; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".js": "application/javascript; charset=utf-8",
  ".mjs": "application/javascript; charset=utf-8",
  ".json": "application/json; charset=utf-8",
  ".map": "application/json; charset=utf-8",
  ".svg": "image/svg+xml",
  ".jpg": "image/jpeg",
  ".jpeg": "image/jpeg",
  ".png": "image/png",
  ".gif": "image/gif",
  ".webp": "image/webp",
  ".ico": "image/x-icon",
  ".woff": "font/woff",
  ".woff2": "font/woff2",
  ".ttf": "font/ttf",
  ".txt": "text/plain; charset=utf-8"
};

const state = {
  revision: "",
  activityList: { Activities: [] },
  mapList: { ButtonMaps: [] },
  functionList: { FunctionMaps: [] },
  deviceList: { DevicesWithFeatures: [] },
  currentActivityId: "-1",
  haState: { version: 0, receivedMs: 0, states: [], rates: new Map() },
  events: []
};

function newRevision() {
  return `${crypto.randomBytes(4).toString("hex")}-${crypto.randomBytes(4).toString("hex")}`;
}

function loadFixture(name) {
  // Names are fixture files in fixtures/, never paths from a request.
  const file = typeof name === "string" && /^[a-z0-9-]+$/.test(name)
    ? path.join(FIXTURE_DIR, `${name}.json`)
    : FIXTURE_PATH;
  const parsed = JSON.parse(fs.readFileSync(file, "utf8"));
  state.revision = typeof parsed.revision === "string" && parsed.revision
    ? parsed.revision
    : newRevision();
  state.activityList = parsed.activityList || { Activities: [] };
  state.mapList = parsed.mapList || { ButtonMaps: [] };
  state.functionList = parsed.functionList || { FunctionMaps: [] };
  state.deviceList = parsed.deviceList || { DevicesWithFeatures: [] };
  state.currentActivityId = "-1";
  state.haState = { version: 0, receivedMs: 0, states: [], rates: new Map() };
  state.fixture = parsed; // for the sim's content resources (favorites)
}

function logEvent(entry) {
  state.events.push({ ts: new Date().toISOString(), ...entry });
  if (state.events.length > EVENT_LOG_LIMIT) {
    state.events.splice(0, state.events.length - EVENT_LOG_LIMIT);
  }
}

function canonical(value) {
  if (Array.isArray(value)) return value.map(canonical);
  if (value && typeof value === "object") {
    const out = {};
    for (const key of Object.keys(value).sort()) out[key] = canonical(value[key]);
    return out;
  }
  return value;
}

function jsonEqual(a, b) {
  return JSON.stringify(canonical(a)) === JSON.stringify(canonical(b));
}

function sendJson(res, status, payload, extraHeaders = {}) {
  const body = `${JSON.stringify(payload)}\n`;
  res.writeHead(status, {
    "Content-Type": "application/json; charset=utf-8",
    "Content-Length": Buffer.byteLength(body),
    "Cache-Control": "no-store",
    ...extraHeaders
  });
  res.end(body);
}

function sendError(res, status, error, extra = {}) {
  sendJson(res, status, { ok: false, error, ...extra });
}

function readBodyBuffer(req) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let size = 0;
    req.on("data", (chunk) => {
      size += chunk.length;
      if (size > MAX_BODY) {
        reject(new Error("request body is too large for this hub"));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on("end", () => resolve(Buffer.concat(chunks)));
    req.on("error", reject);
  });
}

async function readBody(req) {
  return (await readBodyBuffer(req)).toString("utf8");
}

async function parseParams(req, url) {
  const params = {};
  for (const [key, value] of url.searchParams) params[key] = value;
  if (req.method === "POST" || req.method === "PUT" || req.method === "PATCH") {
    const buffer = await readBodyBuffer(req);
    const type = String(req.headers["content-type"] || "").split(";")[0].trim().toLowerCase();
    if (type === "application/octet-stream") {
      Object.defineProperty(params, "__binary", { value: buffer, enumerable: false });
      return params;
    }
    const raw = buffer.toString("utf8");
    if (raw) {
      if (type === "application/json") {
        try {
          const parsed = JSON.parse(raw);
          // The raw body, for routes that check JSON tokens the way codex_webui does.
          Object.defineProperty(params, "__raw", { value: raw, enumerable: false });
          if (parsed && typeof parsed === "object" && !Array.isArray(parsed)) {
            Object.assign(params, parsed);
          } else {
            params.__json = parsed;
          }
        } catch {
          throw Object.assign(new Error("invalid JSON body"), { status: 400 });
        }
      } else {
        // application/x-www-form-urlencoded and anything else form-like
        for (const [key, value] of new URLSearchParams(raw)) params[key] = value;
      }
    }
  }
  return params;
}

function devicesWithFeatures() {
  return Array.isArray(state.deviceList.DevicesWithFeatures)
    ? state.deviceList.DevicesWithFeatures
    : [];
}

function findDeviceEntry(deviceId) {
  const id = String(deviceId);
  return devicesWithFeatures().find((entry) =>
    String(entry && entry.Device && entry.Device["Id-"]) === id);
}

/* #307: what the hub believes each device is on. The sim keeps it in memory
   and starts every device on the first input in its list, like the engine
   does at boot; POST /api/device-state corrects it and sends nothing. */
const simTrackedInputs = new Map();

function trackedInputNames(entry) {
  const feature = (entry?.DeviceFeatures ?? []).find((f) => String(f?.__type ?? "").includes("InputFeature"));
  const inputs = Array.isArray(feature?.Inputs) ? feature.Inputs : [];
  return inputs
    .filter((input) => input?.InputName)
    .slice()
    .sort((a, b) => (Number(a.InputOrder) || 0) - (Number(b.InputOrder) || 0))
    .map((input) => String(input.InputName));
}

/* A device that reports its own state is not tracked, like the hub's. */
function simTracksInput(entry) {
  const device = entry?.Device ?? {};
  const autoId = String(device.AutoDetectedDevice?.Id ?? "");
  const transport = Number(device.Transport ?? 1);
  const network = (transport & 64) === 64 ||
    (entry?.Commands ?? []).some((c) => (Number(c?.TransportType ?? 1) & 64) === 64);
  if (network) return false;
  if (autoId.startsWith("melodious-")) return false;
  if (String(device.Manufacturer ?? "").toLowerCase().includes("home assistant")) return false;
  return trackedInputNames(entry).length > 0;
}

function simTrackedInputMap() {
  const out = {};
  for (const entry of devicesWithFeatures()) {
    if (!simTracksInput(entry)) continue;
    const id = String(entry.Device["Id-"]);
    out[id] = simTrackedInputs.has(id) ? simTrackedInputs.get(id) : null;
  }
  return out;
}

function handleDeviceStateGet(res) {
  sendJson(res, 200, { ok: true, localOnly: true, trackedInputs: simTrackedInputMap() });
}

function handleDeviceStateSet(res, params) {
  const deviceId = String(params.deviceId ?? "");
  const stateName = String(params.state ?? "");
  const value = String(params.value ?? "");
  if (!/^\d{1,18}$/.test(deviceId) || stateName !== "Input" || !value || value.length > 64 ||
      /["\\]/.test(value) || /[\u0000-\u001f\u007f]/.test(value)) {
    sendError(res, 400, 'body must contain a numeric deviceId, the state "Input" and the name of an input');
    return;
  }
  const entry = findDeviceEntry(deviceId);
  if (!entry) {
    sendError(res, 422, `the hub has no device ${deviceId}`, { localOnly: true });
    return;
  }
  if (!simTracksInput(entry)) {
    sendError(res, 422, `device ${deviceId} reports its own state`, { localOnly: true });
    return;
  }
  if (!trackedInputNames(entry).includes(value)) {
    sendError(res, 422, `device ${deviceId} has no input called ${value}`, { localOnly: true });
    return;
  }
  simTrackedInputs.set(deviceId, value);
  logEvent({ kind: "device-state", deviceId, value, sent: false });
  sendJson(res, 200, {
    ok: true,
    localOnly: true,
    deviceId,
    state: "Input",
    value,
    sent: false
  });
}

function summarizeCommand(command) {
  const keycode = command && command.KeyCode ? String(command.KeyCode) : "";
  return {
    id: String((command && command["Id-"]) ?? 0),
    name: String((command && (command.Name ?? command.CommandName)) ?? ""),
    keycode,
    protocolId: Number((command && command.ProtocolId) ?? 0),
    learned: Boolean(command && command.IsLearned),
    raw: Boolean(command && command.Raw != null && !keycode)
  };
}

function activities() {
  return Array.isArray(state.activityList.Activities) ? state.activityList.Activities : [];
}

function activityExists(activityId) {
  const id = String(activityId);
  return activities().some((activity) => String(activity["Id-"] ?? activity.Id) === id);
}

function stateReply() {
  // Mirrors harmony.engine?getCurrentActivity; activity-ui.js extractCurrentActivity()
  // accepts a nested "result" / "activityId" key in the JSON reply string.
  return JSON.stringify({ result: state.currentActivityId, code: 200, msg: "OK" });
}

const HA_STATE_STALE_MS = 90000;
const HA_STATE_RATE_LIMIT_MS = 1000;
const MAX_HA_STATE_BODY = 65536;
const MAX_HA_STATES = 64;

function currentHaStateSnapshot() {
  const version = state.haState.version;
  const receivedMs = state.haState.receivedMs;
  const stale = version <= 0 || !receivedMs || (Date.now() - receivedMs) > HA_STATE_STALE_MS;
  return { version, stale, states: state.haState.states };
}

async function handleHaStatePost(req, res) {
  let raw;
  try {
    raw = await readBody(req);
  } catch (error) {
    sendError(res, error.status || 413, error.message || "bad request body");
    return;
  }
  if (Buffer.byteLength(raw, "utf8") > MAX_HA_STATE_BODY) {
    sendError(res, 413, "state push exceeds 64 KiB");
    return;
  }
  let parsed = null;
  try {
    parsed = raw ? JSON.parse(raw) : null;
  } catch {
    sendError(res, 400, "body contains unbalanced JSON");
    return;
  }
  if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) {
    sendError(res, 400, "body must be one JSON object with a states array");
    return;
  }
  if (!("states" in parsed)) {
    sendError(res, 400, "body is missing its states array");
    return;
  }
  if (!Array.isArray(parsed.states)) {
    sendError(res, 400, "states must be a JSON array");
    return;
  }
  if (parsed.states.length > MAX_HA_STATES) {
    sendError(res, 400, `at most ${MAX_HA_STATES} states are accepted per push`);
    return;
  }
  if (parsed.states.some((item) => !item || typeof item !== "object" || Array.isArray(item))) {
    sendError(res, 400, "each entry in states must be a JSON object");
    return;
  }
  const ip = req.socket?.remoteAddress || "127.0.0.1";
  const now = Date.now();
  const lastMs = state.haState.rates.get(ip) || 0;
  if (lastMs && now >= lastMs && (now - lastMs) < HA_STATE_RATE_LIMIT_MS) {
    sendJson(res, 429, { ok: false, error: "at most one state push per second is accepted" }, { "Retry-After": "2" });
    return;
  }
  state.haState.rates.set(ip, now);
  state.haState.version += 1;
  state.haState.receivedMs = now;
  state.haState.states = parsed.states;
  logEvent({ kind: "ha-state", version: state.haState.version, stored: parsed.states.length });
  sendJson(res, 200, { ok: true, version: state.haState.version, stored: parsed.states.length });
}

function handleHaStateGet(res, params) {
  const sinceRaw = String(params.since ?? "").trim();
  const since = /^\d+$/.test(sinceRaw) ? Number(sinceRaw) : -1;
  const snap = currentHaStateSnapshot();
  const changed = !(since >= 0 && since === snap.version && !snap.stale);
  sendJson(res, 200, {
    ok: true,
    code: changed ? 200 : 304,
    version: snap.version,
    changed,
    stale: snap.stale,
    states: snap.states
  });
}

function handleActivityConfig(res) {
  const ha = currentHaStateSnapshot();
  sendJson(res, 200, {
    ok: true,
    revision: state.revision,
    activityList: state.activityList,
    mapList: state.mapList,
    functionList: state.functionList,
    deviceList: state.deviceList,
    haStateVersion: ha.version,
    haState: ha
  });
}

// The hub's codexactivity CommitDeviceSettings, against the fixture.
function handleDeviceSettings(res, params) {
  const deviceId = String(params.deviceId ?? "");
  const settings = params.settings;
  if (!/^\d{1,18}$/.test(deviceId) || !settings || typeof settings !== "object" || Array.isArray(settings)) {
    sendError(res, 400, "body must contain a numeric deviceId and a settings object");
    return;
  }
  const devices = state.deviceList.DevicesWithFeatures;
  const index = devices.findIndex((entry) => String(entry?.Device?.["Id-"]) === deviceId);
  if (index < 0) {
    sendError(res, 422, `DeviceList has no device ${deviceId}`);
    return;
  }
  const errors = validateDeviceSettings(settings, commandNames(devices[index]), {
    wakeOnly: isSwitch2Entry(devices[index]),
  });
  // As the hub does: only IR devices have an IR output.
  if (settings.irOutput != null && !isIrDevice(devices[index])) {
    errors.push("irOutput applies only to IR devices");
  }
  if (settings.inputs && typeof settings.inputs === "object") {
    const kept = settings.inputs.type === "none"
      ? []
      : (Array.isArray(settings.inputs.list) ? settings.inputs.list : []).map((i) => String(i?.name ?? "").trim());
    for (const use of inputsInUse({ activityList: state.activityList }, deviceId, kept)) {
      errors.push(`activity "${use.activity}" switches it to ${use.input}`);
    }
  }
  if (errors.length) {
    sendError(res, 422, errors.join(" "));
    return;
  }
  devices[index] = applyDeviceSettings(devices[index], settings);
  logEvent({ kind: "device-settings", deviceId });
  sendJson(res, 200, {
    ok: true,
    saved: true,
    localOnly: true,
    deviceId,
    message: "Device settings were saved and reloaded in the Hub engine."
  });
}

function handleActivityState(res) {
  sendJson(res, 200, { ok: true, reply: stateReply() });
}

function handleActivityRun(res, params) {
  const activityId = String(params.activityId ?? "").trim();
  if (!/^-?\d+$/.test(activityId) || Number(activityId) < -1) {
    sendError(res, 400, "activityId must be -1 or a non-negative integer");
    return;
  }
  if (activityId !== "-1" && !activityExists(activityId)) {
    sendError(res, 404, `unknown activityId ${activityId}`);
    return;
  }
  // Like the hub: a start inside the activity's time restrictions is refused
  // (engine code 568, answered 409); the running activity always passes.
  const now = new Date();
  if (activityId !== String(state.currentActivityId) &&
      restrictedAt(simRestrictions[activityId], now.getDay(), now.getHours() * 60 + now.getMinutes())) {
    logEvent({ kind: "activity-run", activityId, message: "refused: time restrictions" });
    sendJson(res, 409, {
      ok: false,
      restricted: true,
      error: "This activity can't be started now: it has time restrictions.",
      activityId,
      reply: JSON.stringify({ cmd: "harmony.engine?startActivity", code: "568", msg: "Activity is restricted at this time", data: `activityId=${state.currentActivityId}` })
    });
    return;
  }
  const failure = simSendFailures.get(`activity:${activityId}`);
  if (failure && Number.isInteger(failure.engineCode)) {
    // Like render_activity_run_json: any other engine code is a 502.
    const reply = simEngineReply("harmony.engine?startactivity", failure, failure.dataDeviceId);
    logEvent({ kind: "activity-run", activityId, message: `refused: engine code ${failure.engineCode}` });
    const problem = simSendProblem("", reply, false);
    simMarkProblem(problem, "");
    sendJson(res, 502, {
      ok: false, error: failure.msg || `Harmony activity engine returned code ${failure.engineCode}.`,
      ...problem, activityId, reply,
    });
    return;
  }
  const previousActivityId = String(state.currentActivityId);
  state.currentActivityId = activityId;
  logEvent({ kind: "activity-run", activityId });
  // Simulate activity power-on sequencing firing Switch 2 wake bursts.
  if (activityId !== "-1" && activityId !== previousActivityId) {
    const act = (state.activityList?.Activities ?? []).find((a) => String(a?.["Id-"]) === activityId);
    const orderedRoles = [...(act?.Roles ?? [])].sort((a, b) => Number(a?.PowerOnOrder ?? 1) - Number(b?.PowerOnOrder ?? 1));
    const seen = new Set();
    for (const role of orderedRoles) {
      const devId = String(role?.["DeviceId-"] ?? "");
      if (!devId || seen.has(devId)) continue;
      seen.add(devId);
      const entry = deviceEntries().find((e) => String(e?.Device?.["Id-"]) === devId);
      if (entry && isWolEntry(entry)) {
        const cfg = wolConfigOf(entry);
        const pf = (entry.DeviceFeatures ?? []).find((f) => String(f?.__type ?? "").includes("PowerFeature"));
        const hasWake = Number(pf?.PowerTypeId) === 1 && Array.isArray(pf?.PowerOnActions) && pf.PowerOnActions.length > 0;
        if (hasWake && cfg.mac) {
          logEvent({
            type: "wol-wake",
            source: "activity-start",
            activityId,
            deviceId: devId,
            entity: cfg.entity,
            mac: cfg.mac,
          });
        }
      }
      if (entry && isSwitch2Entry(entry)) {
        const cfg = switch2ConfigOf(entry);
        const pf = (entry.DeviceFeatures ?? []).find((f) => String(f?.__type ?? "").includes("PowerFeature"));
        const hasWake = Number(pf?.PowerTypeId) === 1 && Array.isArray(pf?.PowerOnActions) && pf.PowerOnActions.length > 0;
        if (hasWake && cfg.switch2Mac && cfg.controllerMac && cfg.pid) {
          const payload = buildSwitch2WakePayload(cfg.switch2Mac, cfg.pid);
          logEvent({
            type: "switch2-wake",
            source: "activity-start",
            activityId,
            deviceId: devId,
            entity: cfg.entity,
            switch2Mac: cfg.switch2Mac,
            controllerMac: cfg.controllerMac,
            pid: cfg.pid,
            payloadHex: Buffer.from(payload).toString("hex").toUpperCase(),
          });
        }
      }
    }
  }
  sendJson(res, 200, {
    ok: true,
    activityId,
    reply: JSON.stringify({ code: 200, msg: "OK", activityId })
  });
}

/* Sim only: the next activity saves fail the way the hub's can (POST
   /api/sim/save-fault {"faults": [...]}), one per save, in order:
   "busy" plain-text 503 with Retry-After (the child cap), "locked" JSON 503
   (the writer lock), "reloading" 500 rolledBack (the engine is reloading),
   "lost" 504 after the save was applied, "pending" 504 with nothing applied,
   "other" another writer renames the last activity first (a 409 the editor
   rebases past), "same" another writer renames the first one (a conflict). */
let simSaveFaults = [];

function simSaveFault(res, params) {
  const fault = simSaveFaults.shift();
  if (!fault) return false;
  if (fault === "busy") {
    res.writeHead(503, { "Content-Type": "text/plain; charset=utf-8", "Retry-After": "5", "Cache-Control": "no-store" });
    res.end("hub busy, try again\n");
  } else if (fault === "locked") {
    sendJson(res, 503, { ok: false, error: "another change is still being saved on the hub; try again" });
  } else if (fault === "reloading") {
    sendJson(res, 500, { ok: false, saved: false, localOnly: true, rolledBack: true, error: "The hub is still loading its last change. Nothing was saved: try again in a minute." });
  } else if (fault === "stuck") {
    // The hub's one answer once its engine is not coming back from its last
    // reload (codexactivity.lua engineReload.restartError, restartNeeded).
    sendJson(res, 500, { ok: false, saved: false, localOnly: true, rolledBack: true, restartNeeded: true, error: "The hub has not finished loading its last change and is not going to. Nothing was saved. Restart the hub (unplug it for ten seconds), wait two minutes and try again." });
  } else if (fault === "pending") {
    sendJson(res, 504, { ok: false, saved: false, pending: true, localOnly: true, rolledBack: false, error: "the hub is still applying this save; reload in a minute to see whether it landed" });
  } else if (fault === "lost") {
    handleActivitySave({ writeHead() {}, end() {} }, params);
    sendJson(res, 504, { ok: false, saved: false, pending: true, localOnly: true, rolledBack: false, error: "the hub is still applying this save; reload in a minute to see whether it landed" });
  } else if (fault === "other" || fault === "same") {
    const list = state.activityList.Activities ?? [];
    const target = fault === "same" ? list[0] : list[list.length - 1];
    if (target) target.Name = `${target.Name} (renamed elsewhere)`;
    state.revision = newRevision();
    return false;
  } else {
    return false;
  }
  return true;
}

function handleActivitySave(res, params) {
  const { baseRevision, activityList, mapList, functionList } = params;
  const syncRemote = params.syncRemote === true || params.syncRemote === "true" || params.syncRemote === "1";
  const hasAct = Object.hasOwn(params, "activityList");
  const hasMap = Object.hasOwn(params, "mapList");
  const hasFn = Object.hasOwn(params, "functionList");
  if ((!hasAct && !hasMap && !hasFn && !syncRemote) ||
      (hasAct && (!activityList || typeof activityList !== "object" || Array.isArray(activityList))) ||
      (hasMap && (!mapList || typeof mapList !== "object" || Array.isArray(mapList))) ||
      (hasFn && (!functionList || typeof functionList !== "object" || Array.isArray(functionList)))) {
    sendError(res, 400, "body must contain activityList, mapList, or functionList JSON objects");
    return;
  }
  if (hasAct && !Array.isArray(activityList.Activities)) {
    sendError(res, 400, "activityList must contain an Activities array");
    return;
  }
  if (hasMap && !Array.isArray(mapList.ButtonMaps)) {
    sendError(res, 400, "mapList must contain a ButtonMaps array");
    return;
  }
  if (hasFn && !Array.isArray(functionList.FunctionMaps)) {
    sendError(res, 400, "functionList must contain a FunctionMaps array");
    return;
  }
  if (!baseRevision || String(baseRevision) !== state.revision) {
    sendJson(res, 409, {
      ok: false,
      error: "activity resources changed since this editor loaded; reload and try again",
      revision: state.revision
    });
    return;
  }
  const nextAct = hasAct ? activityList : state.activityList;
  const nextMap = hasMap ? mapList : state.mapList;
  const nextFn = hasFn ? functionList : state.functionList;
  const activityChanged = hasAct && !jsonEqual(nextAct, state.activityList);
  const mapChanged = hasMap && !jsonEqual(nextMap, state.mapList);
  const functionChanged = hasFn && !jsonEqual(nextFn, state.functionList);
  state.activityList = nextAct;
  state.mapList = nextMap;
  state.functionList = nextFn;
  state.revision = newRevision();
  const remoteRefreshed = activityChanged || mapChanged || functionChanged || syncRemote;
  let message;
  if (!activityChanged && !mapChanged && !functionChanged && !syncRemote) {
    message = "Activity resources already matched the Hub; no write was needed.";
  } else if (!activityChanged && !mapChanged && !functionChanged) {
    message = "The local activity engine and paired-remote configuration revision were refreshed.";
  } else {
    message = "Activities were saved locally, reloaded in the Hub engine, and published as a new paired-remote configuration revision.";
  }
  sendJson(res, 200, {
    ok: true,
    saved: true,
    localOnly: true,
    activityChanged,
    mapChanged,
    functionChanged,
    remoteRefreshed,
    synced: false,
    syncQueued: false,
    syncConflict: false,
    revision: state.revision,
    message,
    reply: JSON.stringify({ code: 200, msg: "OK", simulated: true })
  });
}

function handleActivitySync(res) {
  state.revision = newRevision();
  sendJson(res, 200, {
    ok: true,
    localOnly: true,
    remoteRefreshed: true,
    syncQueued: false,
    synced: false,
    revision: state.revision,
    message: "The local activity engine and paired-remote configuration revision were refreshed.",
    reply: JSON.stringify({ code: 200, msg: "OK", simulated: true })
  });
}

function handleInventory(res) {
  const devices = devicesWithFeatures().map((entry) => {
    const device = (entry && entry.Device) || {};
    const commands = Array.isArray(entry && entry.Commands) ? entry.Commands : [];
    return {
      id: String(device["Id-"] ?? ""),
      name: String(device.Name ?? ""),
      manufacturer: String(device.Manufacturer ?? ""),
      model: String(device.Model ?? ""),
      type: String(device.DeviceTypeDisplayName ?? ""),
      controlPort: Number(device.ControlPort ?? 7),
      transport: Number(device.Transport ?? 1),
      commands: commands.map(summarizeCommand)
    };
  });
  const totalCommandCount = devices.reduce((sum, device) => sum + device.commands.length, 0);
  sendJson(res, 200, {
    ok: true,
    deviceCount: devices.length,
    totalCommandCount,
    displayDeviceLimit: LIMITS.devices,
    displayCommandLimit: MAX_IR_COMMANDS,
    storageCommandLimit: LIMITS.storedCommands,
    batchCommandLimit: LIMITS.batchCommands,
    requestBodyLimit: MAX_BODY,
    resourceFileLimit: 4 * 1024 * 1024,
    devices,
    hubId: "12345678-sim",
    limits: {}
  });
}

function handleDeviceCommands(res, params) {
  const deviceId = String(params.deviceId ?? "").trim();
  if (!/^[0-9A-Za-z_-]{1,63}$/.test(deviceId)) {
    sendError(res, 400, "invalid IR device id");
    return;
  }
  const entry = findDeviceEntry(deviceId);
  if (!entry) {
    sendError(res, 404, "device not found");
    return;
  }
  const commands = (Array.isArray(entry.Commands) ? entry.Commands : []).map(summarizeCommand);
  sendJson(res, 200, { ok: true, deviceId, commands, count: commands.length });
}

const holds = new Map();

/* Sim only: sends and starts that fail the way the hub's do (POST
   /api/sim/send-failure). Key "device:<id>" or "activity:<id>" → { engineCode,
   msg, btFailed }. */
const simSendFailures = new Map();

/* The engine's answer for an injected failure, as codex_hbus prints it. */
function simEngineReply(cmd, failure, deviceId) {
  return JSON.stringify({
    cmd, code: failure.engineCode, id: "codex-sim", msg: failure.msg ?? "",
    ...(deviceId ? { data: { deviceId } } : {}),
  });
}

/* codex_webui.c write_send_problem: engineCode, and needsPairing when pairing
   is the fix. */
function simSendProblem(deviceId, reply, btFailed) {
  const out = {};
  let parsed = null;
  try { parsed = JSON.parse(reply); } catch (_) {}
  // The engine may write its code quoted; the hub reads both.
  const rawCode = parsed?.code;
  const code = Number.isInteger(rawCode) ? rawCode : typeof rawCode === "string" && /^\d+$/.test(rawCode) ? Number(rawCode) : null;
  if (code !== null) out.engineCode = code;
  let kind = "", reason = "";
  if (btFailed || code === 506) [kind, reason] = ["bluetooth", "bt-not-connected"];
  else if (code === 403 && String(parsed?.msg ?? "").includes("Reauthentication")) [kind, reason] = ["ip-register", "ip-reauth"];
  const named = typeof parsed?.data?.deviceId === "string" ? parsed.data.deviceId : "";
  const id = named || deviceId;
  if (kind === "bluetooth") {
    // A Bluetooth keyboard target fails the same way; the hub names its kind.
    const entry = (state.deviceList.DevicesWithFeatures ?? []).find((e) => String(e?.Device?.["Id-"]) === id);
    if (entry && pairingKindOf(entry) === "bt-keyboard") kind = "bt-keyboard";
  }
  if (reason && id) out.needsPairing = { deviceId: id, kind, reason };
  return out;
}

function handleSimSendFailure(res, params) {
  const deviceId = String(params.deviceId ?? "");
  const activityId = String(params.activityId ?? "");
  const key = deviceId ? `device:${deviceId}` : activityId ? `activity:${activityId}` : "";
  if (!key) {
    if (params.clear) {
      simSendFailures.clear();
      sendJson(res, 200, { ok: true, failures: [] });
      return;
    }
    sendError(res, 400, "deviceId or activityId is required");
    return;
  }
  const engineCode = Number(params.engineCode);
  const btFailed = Boolean(params.btFailed);
  if (params.clear || (!btFailed && !Number.isInteger(engineCode))) simSendFailures.delete(key);
  else {
    simSendFailures.set(key, {
      engineCode: Number.isInteger(engineCode) ? engineCode : null, msg: String(params.msg ?? ""), btFailed,
      // A start's reply may name the member device that failed (data.deviceId).
      dataDeviceId: String(params.dataDeviceId ?? ""),
    });
  }
  sendJson(res, 200, { ok: true, failures: [...simSendFailures.keys()] });
}

/* GET /api/pairing (codex_webui.c render_pairing_json): markers a failed send
   leaves (deviceId → { reason, command }), and the Sony-style registrations
   the engine would hold (POST /api/sim/pairing). */
const simPairingMarkers = new Map();
const simCookies = new Set();

function simMarkProblem(problem, command) {
  // The hub keeps markers only for device ids that are digits.
  if (problem?.needsPairing && /^\d{1,32}$/.test(problem.needsPairing.deviceId)) simPairingMarkers.set(problem.needsPairing.deviceId, { reason: problem.needsPairing.reason, command: command ?? "" });
}

/* A send worked: the marker goes when it was the command that failed, or on
   any send for a Bluetooth connect failure. */
function simSendWorked(deviceId, command) {
  const marker = simPairingMarkers.get(deviceId);
  if (marker && (marker.reason === "bt-not-connected" || !marker.command || marker.command === command)) simPairingMarkers.delete(deviceId);
}

function handlePairing(res) {
  const out = [];
  for (const entry of state.deviceList.DevicesWithFeatures ?? []) {
    const id = String(entry?.Device?.["Id-"] ?? "");
    const kind = pairingKindOf(entry);
    if (!id || !kind) continue;
    let deviceState = "unknown";
    if (kind === "ip-register") deviceState = simCookies.has(id) ? "paired" : "not-paired";
    else if (kind === "bluetooth") {
      const addr = String(entry.Device.BTAddress ?? "");
      if (!addr || addr === "00:00:00:00:00:00") deviceState = "not-paired";
      // The engine's own record of pairing it at that address: this hub.
      else if (simBtPaired.get(id)?.toLowerCase() === addr.toLowerCase()) deviceState = "paired";
    }
    const marker = simPairingMarkers.get(id);
    out.push({ deviceId: id, kind, state: marker ? "needs-attention" : deviceState, ...(marker ? { reason: marker.reason } : {}), name: String(entry.Device.Name ?? "") });
  }
  sendJson(res, 200, { ok: true, devices: out });
}

/* Pairing what the stock engine pairs (codex_webui.c render_pairing_start/
   finish/cancel/find): a fake Sony TV at SIM_SONY_HOST that wants code 1234,
   and a Bluetooth device that "picks" the hub SIM_BT_PICK_MS after start (or
   at once: POST /api/sim/pairing {deviceId, btSelected: true}). */
const SIM_SONY_HOST = "192.168.1.60";
const SIM_BT_PICK_MS = 4000;
const simBtPairing = new Map(); // deviceId → { started, selected }
const simBtPaired = new Map();  // deviceId → address the engine saved (its settings btAddresses)

function simPairTarget(res, params) {
  const deviceId = typeof params.deviceId === "string" ? params.deviceId : "";
  if (!deviceId) {
    sendError(res, 400, "Say which device: deviceId.");
    return null;
  }
  const entry = (state.deviceList.DevicesWithFeatures ?? []).find((e) => String(e?.Device?.["Id-"]) === deviceId);
  if (!entry) {
    sendError(res, 404, "There's no such device on this hub.");
    return null;
  }
  const kind = pairingKindOf(entry);
  if (kind !== "ip-register" && kind !== "bluetooth") {
    sendError(res, 409, "This device doesn't pair here. Network TVs and LG TVs pair from their own pages.");
    return null;
  }
  return { deviceId, entry, kind };
}

function simPairHost(res, params) {
  const host = typeof params.host === "string" ? params.host : "";
  if (!isPairingHost(host)) {
    sendError(res, 400, "Give the TV's address on your network, four numbers such as 192.168.1.40.");
    return "";
  }
  if (host !== SIM_SONY_HOST) {
    sendError(res, 502, `Nothing answered at ${host}. Check that the TV is on and the address is right.`);
    return "";
  }
  return host;
}

function handlePairingFind(res, url) {
  const deviceId = url.searchParams.get("deviceId") ?? "";
  const entry = /^\d+$/.test(deviceId) ? (state.deviceList.DevicesWithFeatures ?? []).find((e) => String(e?.Device?.["Id-"]) === deviceId) : null;
  if (!entry) {
    sendError(res, 404, "There's no such device on this hub.");
    return;
  }
  const usn = String(entry.Device.AutoDetectedDevice?.USN ?? "");
  const searched = usn.includes("::") && Boolean(entry.Device.AutoDetectedDevice?.Id);
  setTimeout(() => sendJson(res, 200, { ok: true, searched, found: searched ? [{ host: SIM_SONY_HOST, match: true }] : [] }), 600);
}

function handlePairingStart(res, params) {
  const t = simPairTarget(res, params);
  if (!t) return;
  if (t.kind === "ip-register") {
    if (!simPairHost(res, params)) return;
    logEvent({ kind: "pairing", deviceId: t.deviceId, message: "Sony TV shows a code (sim: 1234)" });
    sendJson(res, 200, { ok: true, step: "code" });
    return;
  }
  simBtPairing.set(t.deviceId, { started: Date.now(), selected: false });
  logEvent({ kind: "pairing", deviceId: t.deviceId, message: "Hub offers \"Harmony Keyboard\"" });
  sendJson(res, 200, { ok: true, step: "select" });
}

function handlePairingFinish(res, params) {
  const t = simPairTarget(res, params);
  if (!t) return;
  if (t.kind === "ip-register") {
    if (!simPairHost(res, params)) return;
    const code = typeof params.code === "string" ? params.code : "";
    if (!/^\d{4,8}$/.test(code)) {
      sendError(res, 400, "Type the code from the TV: 4 digits.");
      return;
    }
    if (code !== "1234") {
      sendJson(res, 409, { ok: false, error: "The TV didn't accept that code. Ask for a new one and type it.", wrongCode: true });
      return;
    }
    simCookies.add(t.deviceId);
    simPairingMarkers.delete(t.deviceId);
    sendJson(res, 200, { ok: true, step: "done", reloading: true });
    return;
  }
  const session = simBtPairing.get(t.deviceId);
  if (!session || (!session.selected && Date.now() - session.started < SIM_BT_PICK_MS)) {
    sendJson(res, 200, { ok: true, step: "select", waiting: true });
    return;
  }
  simBtPairing.delete(t.deviceId);
  // The hub writes the address the engine paired whenever it differs.
  t.entry.Device.BTAddress = "AA:BB:CC:DD:EE:01";
  simBtPaired.set(t.deviceId, "AA:BB:CC:DD:EE:01");
  simPairingMarkers.delete(t.deviceId);
  sendJson(res, 200, { ok: true, step: "done" });
}

function simAddSony() {
  const list = state.deviceList.DevicesWithFeatures ?? (state.deviceList.DevicesWithFeatures = []);
  const existing = list.find((e) => e?.Device?.RegisterSection && e.Device.Name === "Sony TV");
  if (existing) return String(existing.Device["Id-"]);
  const id = 79990001;
  list.push({
    Device: {
      "Id-": id, Name: "Sony TV", Manufacturer: "Sony", Model: "KD-55X85J", DeviceTypeDisplayName: "Television", Type: "Television",
      Transport: 65, BTAddress: null, ControlPort: 7,
      AutoDetectedDevice: { Name: "Sony TV", Model: "KD-55X85J", Id: "5a1e0001-0000-4c34-ad27-b76bd9128788", Manufacturer: "Sony",
        USN: "uuid:5a1e0001-0000-4c34-ad27-b76bd9128788::urn:schemas-sony-com:service:IRCC:1", Class: "SonyIpTv" },
      RegisterSection: { Header: "{\"Authorization\":\"{Authorization}\"}", Parameters: [], Timeout: "10", Url: "http://{IP}/sony/accessControl", Method: "POST", Body: "{}" },
    },
    Commands: ["PowerOn", "VolumeUp", "VolumeDown"].map((name, i) => ({
      Raw: null, "FunctionId-": 0, KeyCode: null, Parameters: null, TransportType: 64, Name: name,
      FunctionGroupId: 0, ProtocolId: 0, CommandTypeId: name, IsLearned: false, "Id-": id * 10 + i,
    })),
  });
  state.revision = newRevision();
  return String(id);
}

/* An injected failure for one send: { reply, btFailed } or null. */
function simSendFailure(deviceId, holdId) {
  const failure = simSendFailures.get(`device:${deviceId}`);
  // The hub counts only the engine's 200 as sent: an injected 200 is a send that works.
  if (!failure || (!failure.btFailed && failure.engineCode === 200)) return null;
  if (failure.btFailed) {
    return { reply: `Could not connect Bluetooth device ${deviceId} at 00:11:22:33:44:55 (native code 500).`, btFailed: true };
  }
  const reply = simEngineReply("harmony.engine?holdaction", failure, holdId ? deviceId : "");
  return { reply: holdId ? reply : `${reply}\n`, btFailed: false };
}

function handleIrSend(res, params) {
  const deviceId = String(params.deviceId ?? "").trim();
  const command = String(params.command ?? "").trim();
  if (!deviceId || !command || !/^[0-9A-Za-z _+\-.:/]{1,127}$/.test(command)) {
    sendError(res, 400, "invalid IR command request");
    return;
  }
  // Hold-to-repeat (render_ir_send_json / hold_run): press starts a hold,
  // hold renews its 700 ms lease, release ends it; one hold at a time.
  const status = String(params.status ?? "");
  const holdId = String(params.holdId ?? "");
  if (status && (!["press", "hold", "release"].includes(status) || !/^[0-9A-Za-z]{8,40}$/.test(holdId))) {
    sendError(res, 400, "invalid IR command request");
    return;
  }
  if (!status) {
    // Always 200 and ok:true, like the hub; "sent" says whether it went out.
    const failure = simSendFailure(deviceId, "");
    logEvent({ kind: "ir", deviceId, command, ...(failure ? { message: failure.reply.trim() } : {}) });
    if (failure) {
      const problem = simSendProblem(deviceId, failure.reply, failure.btFailed);
      simMarkProblem(problem, command);
      sendJson(res, 200, { ok: true, deviceId, command, sent: false, ...problem, reply: failure.reply });
      return;
    }
    simSendWorked(deviceId, command);
    sendJson(res, 200, { ok: true, deviceId, command, sent: true, reply: JSON.stringify({ cmd: "harmony.engine?holdaction", code: 200, id: "codex-sim", msg: "OK" }) + "\n" });
    return;
  }
  const now = Date.now();
  for (const [id, hold] of holds) {
    if (now - hold.lease > 700 || now - hold.started > 30000) holds.delete(id);
  }
  if (status === "press") {
    holds.clear();
    const failure = simSendFailure(deviceId, holdId);
    if (failure) {
      logEvent({ kind: "ir", deviceId, command, status, holdId, message: failure.reply });
      const problem = simSendProblem(deviceId, failure.reply, failure.btFailed);
      simMarkProblem(problem, command);
      sendJson(res, 502, { ok: false, error: failure.reply, ...problem, status, holdId });
      return;
    }
    holds.set(holdId, { started: now, lease: now, deviceId, command });
  } else if (status === "hold") {
    const hold = holds.get(holdId);
    if (!hold) {
      sendJson(res, 410, { ok: false, error: "The hold has ended.", status, holdId });
      return;
    }
    hold.lease = now;
  } else {
    // A hold that ran its course clears a marker, like the hub's holder.
    const hold = holds.get(holdId);
    if (hold) simSendWorked(hold.deviceId, hold.command);
    holds.delete(holdId);
  }
  logEvent({ kind: "ir", deviceId, command, status, holdId });
  sendJson(res, 200, { ok: true, status, holdId });
}

/* -- IR setup: codex_webui.c's /ir/* forms and IR JSON routes -------------
   The /ir/* forms answer with the hub's legacy page: HTTP 200 with the result
   in <div class='msg'>, refusals included; only delete-device answers 409 or
   404. Messages and checks follow the C. Nothing is ever transmitted. */

// The hub's limits are the client's (ir-model.js mirrors codex_webui.c);
// MAX_IR_COMMANDS is the one the client never needs.
const MAX_IR_COMMANDS = 160;
const LAB_DEVICE_NAME = "Temporary IR Test"; // ensure_lab_target_device()
const MAX_CANCELED_RUNS = 64;
const canceledRuns = new Set();
let captureArmed = false;

/* RF remotes (GET /api/remotes, POST /api/remote-pair, POST
   /api/remote-unpair). The sim starts with a Smart Control in slot 1 and a
   Touch in slot 2, with made-up radio IDs, and the stock hal: a pairing window
   lasts a few seconds here; then a new Smart Control joins the first free
   slot and, as hal does, the older one of its kind goes. With multi-remote on
   (POST /api/sim/multi-remote {"on":true}, or SIM_MULTI_REMOTE=1) only a
   remote with a screen or a keyboard replaces an older one, so the new Smart
   Control joins. */
/* The screen remote's background (GET/POST /api/remote-background, GET
   /api/remote-background/image). Like codex_webui and codexactivity: the
   paired Touch's settings, an upload checked for a 240x320 PNG and a 60x80
   thumbnail, the newest picture first in UserImages (at most MaxCount, the
   dropped one's files deleted), "select" for a listed picture and "default"
   for Logitech's. Picture names here are made up. */
const SIM_BG_DEFAULT = "00000000-0000-4000-8000-0000000000d1.png";
const SIM_BG_MAX_BYTES = 32 * 1024;
let simBgSettings = null;
const simBgImages = new Map(); // base name -> PNG bytes
let simBgNext = 1;

function resetSimBackground() {
  simBgImages.clear();
  simBgNext = 1;
  simBgSettings = {
    RemoteName: "Harmony Touch",
    UserImageBucketUri: "https://images.example.invalid/UserImages/105/",
    DefaultImageBucketUri: "https://images.example.invalid/DefaultImages/105/",
    Settings: [
      { SettingId: 1, Name: "UserImages", MaxCount: 5, MinCount: 0, DefaultValue: null, Values: [] },
      { SettingId: 2, Name: "BackgroundImage", MaxCount: 1, MinCount: 0, DefaultValue: SIM_BG_DEFAULT, Values: [SIM_BG_DEFAULT] },
      { SettingId: 5, Name: "ScreenTimeout", MaxCount: 1, MinCount: 0, DefaultValue: null, Values: ["10"] },
    ],
  };
}
resetSimBackground();

function simBgEntry(name) {
  return simBgSettings.Settings.find((s) => s.Name === name);
}

function simBgPng(text, width, height, what) {
  let b64 = String(text ?? "");
  if (!b64) return { error: `The ${what} is missing.` };
  if (b64.startsWith("data:")) {
    const comma = b64.indexOf(",");
    if (comma < 0) return { error: `The ${what} isn't base64.` };
    b64 = b64.slice(comma + 1);
  }
  const bytes = Buffer.from(b64, "base64");
  if (!bytes.length || bytes.length > SIM_BG_MAX_BYTES) return { error: `The ${what} isn't base64, or is larger than 32 KB.` };
  const sig = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  if (bytes.length < 24 || !bytes.subarray(0, 8).equals(sig) || bytes.toString("latin1", 12, 16) !== "IHDR") {
    return { error: `The ${what} isn't a PNG.` };
  }
  const w = bytes.readUInt32BE(16), h = bytes.readUInt32BE(20);
  if (w !== width || h !== height) return { error: `The ${what} must be ${width}x${height} pixels, not ${w}x${h}.` };
  // Only 8-bit RGBA or palette PNGs show on a screen remote (#238, #462);
  // the hub checks the same in stage_png_text and stagedPng.
  if (bytes[24] !== 8 || (bytes[25] !== 6 && bytes[25] !== 3)) {
    return { error: `The ${what} must be an 8-bit RGBA or palette PNG.` };
  }
  return { bytes };
}

function handleRemoteBackgroundSet(res, params) {
  const action = typeof params.action === "string" ? params.action : "";
  const background = simBgEntry("BackgroundImage");
  const user = simBgEntry("UserImages");
  if (action === "upload") {
    const image = simBgPng(params.image, 240, 320, "picture");
    const small = image.error ? null : simBgPng(params.thumbnail, 60, 80, "thumbnail");
    const error = image.error || small.error;
    if (error) {
      sendJson(res, 400, { ok: false, error });
      return;
    }
    const base = `00000000-0000-4000-8000-${String(simBgNext++).padStart(12, "0")}`;
    simBgImages.set(base, image.bytes);
    simBgImages.set(`${base}_small`, small.bytes);
    const saved = `${base}.png`;
    const kept = [saved, ...user.Values.filter((v) => v !== saved)].slice(0, user.MaxCount || 5);
    for (const dropped of user.Values.filter((v) => !kept.includes(v))) {
      const b = dropped.replace(/\.png$/, "");
      simBgImages.delete(b);
      simBgImages.delete(`${b}_small`);
    }
    user.Values = kept;
    background.Values = [saved];
    logEvent({ kind: "remote-background", message: `Background ${saved} saved` });
  } else if (action === "select") {
    const image = typeof params.image === "string" ? params.image : "";
    if (!/^[A-Za-z0-9_-]{1,96}\.png$/.test(image)) {
      sendJson(res, 400, { ok: false, error: "Give the picture to use, as <name>.png." });
      return;
    }
    if (!user.Values.includes(image)) {
      sendJson(res, 422, { ok: false, saved: false, localOnly: true, error: "that picture isn't one of this remote's pictures" });
      return;
    }
    background.Values = [image];
  } else if (action === "default") {
    background.Values = [background.DefaultValue];
  } else {
    sendJson(res, 400, { ok: false, error: "The action must be upload, select or default." });
    return;
  }
  sendJson(res, 200, { ok: true, saved: true, localOnly: true, message: "Saved. Sync the remote to see it." });
}

function handleRemoteBackgroundImage(res, params) {
  const name = String(params.name ?? "");
  if (!/^[A-Za-z0-9_-]{1,96}$/.test(name)) {
    res.writeHead(400, { "Content-Type": "text/plain", "Cache-Control": "no-store" });
    res.end("Give a picture name: letters, digits, _ and -.\n");
    return;
  }
  const bytes = simBgImages.get(name);
  if (!bytes) {
    res.writeHead(404, { "Content-Type": "text/plain", "Cache-Control": "no-store" });
    res.end("That picture isn't saved on this hub.\n");
    return;
  }
  res.writeHead(200, { "Content-Type": "image/png", "Content-Length": bytes.length, "Cache-Control": "no-store" });
  res.end(bytes);
}

/* Remote images (GET/POST /api/remote-images, GET
   /api/remote-images/image, POST /api/activity-icon). Like codexactivity:
   the list comes from the activities' ImageKey (plus _small) and the
   favorites' logos (ci_<uuid>), only listed names are stored (any PNG up to
   512x512), and a new icon is a 70x70 PNG with a 38x38 thumbnail under a
   fresh name. The sim's favorites are made up. */
const SIM_FAVORITES_DEVICE = "74521691"; // the fixture's LG TV, the channel device of two activities
const simFavorites = new Map(); // deviceId -> { etag, positions: [{number, name, image?, station}] }
const simImages = new Map(); // name -> PNG bytes
const simContent = new Map(); // resource name -> resource, for ContentProfileKey fixtures
let simIconNext = 1;
let simFavoriteNext = 1;

/* The stock remote resolves CD_<ContentProfileKey> and the service its
   ContentUser preferences name, then shows the stations that list names,
   in its order (appscommon/favoritesmanager.lua). */
function simContentKey(deviceId) {
  const key = findDeviceEntry(deviceId)?.Device?.ContentProfileKey;
  return (typeof key === "string" || typeof key === "number") && /^[0-9]+$/.test(String(key))
    ? String(key)
    : String(deviceId);
}

function simFavoriteService(contentKey) {
  const entry = simContent.get("ContentUser")?.preferences?.[contentKey];
  if (!entry || typeof entry !== "object") return undefined;
  for (const id in entry) return id; // the remote takes the first pairs() gives
  return undefined;
}

function simStationKey(value) {
  if (typeof value === "string" || typeof value === "number") return String(value);
  if (value && typeof value === "object") return simStationKey(value.id);
  return undefined;
}

function simLineup(serviceId) {
  const byStation = new Map();
  if (["RokuApps", "SonosFavorites", "HeosFavorites"].includes(serviceId)) return byStation;
  const channels = simContent.get(`CS_${serviceId}`)?.channels;
  if (!Array.isArray(channels)) return byStation;
  for (const channel of channels) {
    const station = channel?.station;
    const id = simStationKey(station);
    if (id === undefined) continue;
    const given = station && typeof station === "object" ? station.fullName || station.shortName : "";
    const name = typeof given === "string" ? given.trim() : "";
    byStation.set(id, {
      number: ["string", "number"].includes(typeof channel?.number) ? String(channel.number) : "",
      name: Buffer.from(name).subarray(0, 64).toString(),
      station: id,
    });
  }
  return byStation;
}

function simShownPositions(contentKey, serviceId) {
  const content = simContent.get(`CD_${contentKey}`);
  const dial = content?.services?.[serviceId]?.dialPositions;
  const stations = simContent.get("ContentUser")?.preferences?.[contentKey]?.[serviceId]?.stations;
  if (!Array.isArray(stations)) return [];
  const byStation = new Map();
  for (const p of Array.isArray(dial) ? dial : []) {
    const id = simStationKey(p?.station);
    if (id !== undefined && !byStation.has(id)) byStation.set(id, p);
  }
  const lineup = simLineup(serviceId);
  return stations.map((s) => {
    const id = simStationKey(s);
    const position = byStation.get(id);
    const fallback = lineup.get(id);
    if (!position && !fallback) return null;
    const given = typeof position?.name === "string" ? position.name : "";
    const number = ["string", "number"].includes(typeof position?.number) ? String(position.number) : "";
    return {
      ...fallback,
      ...position,
      number: number || fallback?.number || "",
      name: given.trim() ? given : fallback?.name ?? "",
      station: id,
    };
  }).filter(Boolean);
}

function resetSimFavorites() {
  simFavorites.clear();
  simContent.clear();
  simFavoriteNext = 1;
  simFavorites.set(SIM_FAVORITES_DEVICE, {
    etag: "\"sim-favorites-0\"",
    positions: [
      { number: "2", image: "00000000-0000-4000-8000-00000000c001.png", name: "Kids Channel",
        station: "00000000-0000-4000-8000-0000000051a1" },
      { number: "5", image: "00000000-0000-4000-8000-00000000c002.png", name: "News 24",
        station: "00000000-0000-4000-8000-0000000051a2" },
    ],
  });
  const content = state.fixture?.content;
  if (content && typeof content === "object") {
    for (const [name, resource] of Object.entries(content)) {
      simContent.set(name, structuredClone(resource));
    }
    for (const entry of devicesWithFeatures()) {
      const deviceId = String(entry?.Device?.["Id-"] ?? "");
      if (!deviceId) continue;
      const key = simContentKey(deviceId);
      if (simContent.has(`CD_${key}`)) {
        simFavorites.set(deviceId, { etag: `"sim-content-${deviceId}-0"`, contentKey: key });
      }
    }
  }
}
resetSimFavorites();

function simNeededImages() {
  const out = [];
  const seen = new Set();
  const add = (p) => {
    if (seen.has(p.name)) return;
    seen.add(p.name);
    out.push({ ...p, stored: simImages.has(p.name) });
  };
  for (const a of activities()) {
    const m = typeof a?.ImageKey === "string" ? /^Activity\/([A-Za-z0-9_-]+)\.png$/.exec(a.ImageKey) : null;
    if (!m || m[1].endsWith("_small")) continue;
    const base = typeof a.BaseImageUri === "string" ? a.BaseImageUri : "";
    for (const name of [m[1], `${m[1]}_small`]) {
      add({ kind: "activity", name, activityId: String(a["Id-"]), activityName: a.Name,
        uri: base ? `${base}Activity/${name}.png` : undefined });
    }
  }
  for (const [deviceId, favorites] of simFavorites) {
    for (const pos of simListPositions(favorites)) {
      const uuid = /^([A-Za-z0-9-]+)\.png$/.exec(pos.image ?? "")?.[1];
      if (uuid) {
        add({ kind: "logo", name: `ci_${uuid}`, deviceId, channel: pos.name,
          number: pos.number, uri: `content-image://1.0/image/${uuid}.png` });
      }
    }
  }
  return out;
}

/* Favorite channels (GET/POST /api/favorites), like codexactivity's
   Favorites and CommitFavorites: a device's list is replaced as a whole, an
   uploaded logo gets a fresh name, a kept entry is named by its station. */
const simFavoriteUuid = () => `00000000-0000-4000-8000-${String(0xf00000 + simFavoriteNext++).padStart(12, "0")}`;
const simListPositions = (f) => f.positions ?? simShownPositions(f.contentKey, simFavoriteService(f.contentKey));

/* Why a device can't get a first list, or the key and address it goes under,
   as the hub's favoritesProfile and firstListProblem. A device made on the hub
   has its own number as its key (the sim's own devices leave it out) and no
   address until its first list is saved. */
function simFirstList(deviceId) {
  const device = findDeviceEntry(deviceId)?.Device;
  if (!device) return { problem: "that device isn't on this hub" };
  const key = simContentKey(deviceId);
  const listOf = (uri) => /\/device\/(\d+)-/.exec(uri ?? "")?.[1];
  let address = (key !== deviceId && findDeviceEntry(key)?.Device?.DeviceProfileUri) || device.DeviceProfileUri;
  const unsaved = !address && (device.ContentProfileKey ?? Number(deviceId)) === Number(deviceId);
  if (unsaved) {
    if (devicesWithFeatures().some(({ Device: other }) => other !== device &&
        (String(other?.ContentProfileKey) === key || listOf(other?.DeviceProfileUri) === key))) {
      return { problem: "another device on this hub uses this device's channel list" };
    }
    address = `svcs.melodious.invalid/res/device/${key}-melodious`;
  }
  if (!address) return { problem: "this device was made on the hub and has no channel list to add favorites to" };
  if ((listOf(address) ?? key) !== key) return { problem: "this device's records name two different channel lists" };
  if (Object.values(simContent.get("ContentUser")?.preferences?.[key] ?? {}).some((service) => service?.stations?.length)) {
    return { problem: "the hub has favorites for this device but their channel list is missing" };
  }
  return { key, address, unsaved };
}

/* Its first save: the list, the user record that names its stations (a new
   one on a hub that has none) and the device's address. */
function simStartList(deviceId, { key, address, unsaved }, positions) {
  const user = simContent.get("ContentUser") ?? { id: simFavoriteUuid(), preferences: {} };
  user.preferences ??= {};
  const serviceId = simFavoriteService(key) ?? Object.keys(user.preferences).sort().map(simFavoriteService).find(Boolean) ??
    "{00000000-0000-4000-8000-00000000511e}";
  simContent.set(`CD_${key}`, { id: simFavoriteUuid(), device_profile_uri: address, services: { [serviceId]: { dialPositions: positions } } });
  for (const id of [key, deviceId]) {
    ((user.preferences[id] ??= {})[serviceId] ??= {}).stations = positions.map((position) => ({ id: position.station }));
  }
  if (positions.length) simContent.set("ContentUser", user);
  if (unsaved) findDeviceEntry(deviceId).Device.DeviceProfileUri = address;
  simFavorites.set(deviceId, { etag: `"sim-favorites-${simFavoriteNext++}"`, contentKey: key });
}

function simFavoritesReply(deviceId) {
  const reply = { ok: true, localOnly: true, deviceId, max: 64, count: 0, actionTiles: true };
  const favorites = simFavorites.get(deviceId);
  if (!favorites) {
    reply.exists = false;
    reply.reason = simFirstList(deviceId).problem;
    reply.canCreate = !reply.reason;
    return reply;
  }
  reply.exists = true;
  reply.canCreate = true;
  reply.etag = favorites.etag;
  let positions;
  if (favorites.contentKey !== undefined) {
    const serviceId = simFavoriteService(favorites.contentKey);
    reply.serviceId = serviceId;
    positions = simShownPositions(favorites.contentKey, serviceId);
  } else {
    reply.serviceId = "{00000000-0000-4000-8000-00000000511e}";
    positions = favorites.positions;
  }
  reply.count = positions.length;
  // As the hub: an empty list is left out.
  if (positions.length) {
    reply.positions = positions.map((pos) => {
      const uuid = /^([A-Za-z0-9-]+)\.png$/.exec(pos.image ?? "")?.[1];
      return {
        number: pos.number, name: pos.name, station: pos.station,
        ...(uuid ? { image: pos.image, logo: `ci_${uuid}`, stored: simImages.has(`ci_${uuid}`) } : {}),
        ...(pos.action ? { action: { ...pos.action } } : {}),
      };
    });
  }
  return reply;
}

function handleFavoritesGet(res, params) {
  const deviceId = String(params?.deviceId ?? "");
  if (!/^[0-9]{1,12}$/.test(deviceId)) {
    sendJson(res, 400, { ok: false, error: "deviceId must be a device's number." });
    return;
  }
  sendJson(res, 200, simFavoritesReply(deviceId));
}

function handleFavoritesSet(res, params) {
  const refuse = (status, error) => sendJson(res, status,
    status === 400 ? { ok: false, error } : { ok: false, localOnly: true, error, reply: { ok: false, localOnly: true, error } });
  const deviceId = typeof params.deviceId === "string" ? params.deviceId : "";
  if (!/^[0-9]{1,12}$/.test(deviceId)) return refuse(400, "deviceId must be a device's number, as a string.");
  if (!Array.isArray(params.positions)) return refuse(400, "Send {\"deviceId\":...,\"positions\":[...]} as JSON.");
  const logos = [];
  if (Array.isArray(params.logos)) {
    if (params.logos.length > 64) return refuse(400, "At most 64 new logos in one request.");
    for (const [i, text] of params.logos.entries()) {
      if (typeof text !== "string") return refuse(400, `Logo ${i + 1} isn't an image.`);
      const png = simImagePng(text, 0, 0, "logo");
      if (png.error) return refuse(400, png.error);
      logos.push(png.bytes);
    }
  }
  if (params.positions.length > 64) return refuse(422, "a device can have at most 64 favorites");
  const old = simFavorites.get(deviceId);
  const first = old ? null : simFirstList(deviceId);
  if (old) {
    if (params.etag != null && params.etag !== old.etag) {
      return refuse(422, "the favorites changed on the hub; reload and try again");
    }
  } else if (first.problem) {
    return refuse(422, first.problem);
  }
  const contentKey = old?.contentKey;
  const serviceId = contentKey !== undefined ? simFavoriteService(contentKey) : undefined;
  const content = contentKey !== undefined ? simContent.get(`CD_${contentKey}`) : undefined;
  const dialPositions = contentKey !== undefined
    ? (Array.isArray(content?.services?.[serviceId]?.dialPositions) ? content.services[serviceId].dialPositions : [])
    : null;
  const oldPositions = dialPositions ?? old?.positions ?? [];
  const usedStations = new Set();
  const next = [];
  const newImages = [];
  const numberCount = new Map();
  const tiles = [];
  for (const [i, item] of params.positions.entries()) {
    const label = `favorite ${i + 1}`;
    if (!item || typeof item !== "object") return refuse(422, `${label} isn't an entry`);
    const number = typeof item.number === "number" ? String(item.number) : item.number;
    if (typeof number !== "string" || !/^[0-9.-]{1,8}$/.test(number)) {
      return refuse(422, `${label}: the channel number may only have digits, '.' and '-' (at most 8 characters)`);
    }
    const name = typeof item.name === "string" ? item.name.trim() : "";
    // eslint-disable-next-line no-control-regex
    if (!name || Buffer.byteLength(name) > 64 || /[\x00-\x1f\x7f]/.test(name)) {
      return refuse(422, `${label}: the name must be 1 to 64 bytes of plain text`);
    }
    let entry = {};
    if (item.station != null) {
      const kept = oldPositions.find((pos) => pos.station === item.station);
      if (!kept || usedStations.has(item.station)) return refuse(422, `${label}: that isn't one of this device's favorites`);
      usedStations.add(item.station);
      entry = { ...kept };
    }
    entry.number = number;
    entry.name = name;
    delete entry.image;
    // An action tile: null removes the action, left out keeps what the entry had.
    if (item.action === null) {
      delete entry.action;
    } else if (item.action !== undefined) {
      const action = item.action;
      if (!action || typeof action !== "object" || Array.isArray(action)) {
        return refuse(422, `${label}: the action must name a device and a command`);
      }
      const actionDevice = typeof action.deviceId === "number" ? String(action.deviceId) : action.deviceId;
      if (typeof actionDevice !== "string" || !/^[0-9]{1,12}$/.test(actionDevice)) {
        return refuse(422, `${label}: the action's deviceId must be a device's number`);
      }
      // eslint-disable-next-line no-control-regex
      if (typeof action.command !== "string" || !action.command || Buffer.byteLength(action.command) > 64 || /[\x00-\x1f\x7f]/.test(action.command)) {
        return refuse(422, `${label}: the action's command must be 1 to 64 bytes of plain text`);
      }
      const target = findDeviceEntry(actionDevice);
      if (!target) return refuse(422, `${label}: the action's device isn't on this hub`);
      const commands = [...(target.Commands ?? []), ...(target.Device?.Commands ?? [])];
      if (!commands.some((c) => String(c?.Name ?? "").toLowerCase() === action.command.toLowerCase())) {
        return refuse(422, `${label}: the action's device has no command named ${action.command}`);
      }
      entry.action = { deviceId: actionDevice, command: action.command };
    }
    if (entry.action) tiles.push({ number, label });
    numberCount.set(number, (numberCount.get(number) ?? 0) + 1);
    if (item.logo != null) {
      const bytes = typeof item.logo === "number" ? logos[item.logo] : undefined;
      if (!bytes) return refuse(422, `${label}: the logo wasn't received`);
      newImages.push({ entry, bytes });
    } else if (item.image != null) {
      if (!oldPositions.some((pos) => pos.image === item.image)) {
        return refuse(422, `${label}: that logo isn't one of this device's logos`);
      }
      entry.image = item.image;
    }
    next.push(entry);
  }
  for (const tile of tiles) {
    if (numberCount.get(tile.number) > 1) {
      return refuse(422, `${tile.label}: an action tile needs a number no other favorite uses`);
    }
  }
  if (first?.unsaved && !next.length) return sendJson(res, 200, simFavoritesReply(deviceId));
  for (const { entry, bytes } of newImages) {
    const uuid = simFavoriteUuid();
    simImages.set(`ci_${uuid}`, bytes);
    entry.image = `${uuid}.png`;
  }
  for (const entry of next) {
    if (!entry.station) entry.station = simFavoriteUuid();
  }
  if (first) {
    simStartList(deviceId, first, next);
  } else if (contentKey !== undefined) {
    const service = content?.services?.[serviceId];
    if (service) {
      if (["RokuApps", "SonosFavorites", "HeosFavorites"].includes(serviceId)) {
        const replacement = new Map();
        for (const position of next) if (position.station) replacement.set(String(position.station), position);
        const merged = [];
        for (const position of dialPositions ?? []) {
          const station = position?.station != null ? String(position.station) : "";
          merged.push(replacement.get(station) ?? position);
          replacement.delete(station);
        }
        for (const position of next) {
          if (!position.station || !oldPositions.some((p) => String(p.station) === String(position.station))) merged.push(position);
        }
        service.dialPositions = merged;
      } else {
        const shown = new Set((simContent.get("ContentUser")?.preferences?.[contentKey]?.[serviceId]?.stations ?? [])
          .map((s) => String(s?.id)));
        const unshown = (dialPositions ?? []).filter((p) => p && !shown.has(String(p.station)));
        service.dialPositions = [...next, ...unshown];
      }
    }
    const user = simContent.get("ContentUser");
    if (user) {
      const stations = next.map((position) => ({ id: position.station }));
      user.preferences ??= {};
      for (const key of [contentKey, deviceId]) {
        user.preferences[key] ??= {};
        user.preferences[key][serviceId] ??= {};
        user.preferences[key][serviceId].stations = stations;
      }
    }
    simFavorites.set(deviceId, { etag: `"sim-favorites-${simFavoriteNext++}"`, contentKey });
  } else {
    simFavorites.set(deviceId, { etag: `"sim-favorites-${simFavoriteNext++}"`, positions: next });
  }
  // Logos this device used and no favorite uses now.
  const used = new Set([...simFavorites.values()].flatMap((f) => simListPositions(f).map((pos) => pos.image)));
  for (const pos of oldPositions) {
    if (pos.image && !used.has(pos.image)) simImages.delete(`ci_${pos.image.replace(/\.png$/, "")}`);
  }
  state.revision = newRevision();
  logEvent({ kind: "favorites", message: `${next.length} favorite(s) saved for device ${deviceId}` });
  sendJson(res, 200, simFavoritesReply(deviceId));
}

/* width 0: any size up to 512x512, as codex_webui's stage_png_text(). */
function simImagePng(text, width, height, what) {
  if (width) return simBgPng(text, width, height, what);
  const b64 = String(text ?? "").replace(/^data:[^,]*,/, "");
  const bytes = Buffer.from(b64, "base64");
  if (bytes.length >= 24 && bytes.toString("latin1", 12, 16) === "IHDR") {
    const w = bytes.readUInt32BE(16), h = bytes.readUInt32BE(20);
    if (w < 1 || h < 1 || w > 512 || h > 512) {
      return { error: `The ${what} must be at most 512x512 pixels, not ${w}x${h}.` };
    }
    return simBgPng(text, w, h, what);
  }
  return simBgPng(text, 1, 1, what); // reports missing / not base64 / not a PNG
}

function handleRemoteImagesGet(res, params) {
  const images = simNeededImages();
  // Missing first, as codexactivity lists them; ?offset=N skips N of those.
  const parsed = Math.floor(Number(params?.offset));
  const offset = Number.isFinite(parsed) && parsed > 0 ? parsed : 0;
  const missing = images.filter((p) => !p.stored);
  const listed = [...missing.slice(offset), ...images.filter((p) => p.stored)].slice(0, 100);
  sendJson(res, 200, { ok: true, localOnly: true, images: listed, total: images.length,
    missing: missing.length, offset, truncated: listed.length < images.length,
    contentImageHost: "https://logos.example.invalid" });
}

function handleRemoteImagesSet(res, params) {
  const list = Array.isArray(params.images) ? params.images : null;
  if (!list) {
    sendJson(res, 400, { ok: false, error: "Send {\"images\":[{\"name\":...,\"image\":...}]} as JSON." });
    return;
  }
  if (list.length === 0) {
    sendJson(res, 400, { ok: false, error: "No images were sent." });
    return;
  }
  if (list.length > 64) {
    sendJson(res, 400, { ok: false, error: "At most 64 images in one request." });
    return;
  }
  const staged = [];
  for (const [i, p] of list.entries()) {
    const name = typeof p?.name === "string" ? p.name : "";
    if (!/^[A-Za-z0-9_-]{1,96}$/.test(name)) {
      sendJson(res, 400, { ok: false, error: `Image ${i + 1}: a name is letters, digits, _ and -.` });
      return;
    }
    const png = simImagePng(p.image, 0, 0, name);
    if (png.error) {
      sendJson(res, 400, { ok: false, error: png.error });
      return;
    }
    staged.push({ name, bytes: png.bytes });
  }
  const needed = new Set(simNeededImages().map((p) => p.name));
  const saved = [];
  const failed = [];
  for (const { name, bytes } of staged) {
    if (needed.has(name)) {
      simImages.set(name, bytes);
      saved.push(name);
    } else {
      failed.push({ name, error: "not an image this hub's activities or favorites use" });
    }
  }
  if (!saved.length) {
    sendJson(res, 422, { ok: false, localOnly: true, error: failed[0].error,
      reply: { ok: false, localOnly: true, saved, failed } });
    return;
  }
  logEvent({ kind: "remote-images", message: `${saved.length} image(s) saved` });
  sendJson(res, 200, { ok: true, localOnly: true, saved, failed });
}

function handleActivityIconSet(res, params) {
  const image = simImagePng(params.image, 70, 70, "icon");
  const small = image.error ? null : simImagePng(params.thumbnail, 38, 38, "icon thumbnail");
  const error = image.error || small.error;
  if (error) {
    sendJson(res, 400, { ok: false, error });
    return;
  }
  const name = `00000000-0000-4000-8000-${String(simIconNext++).padStart(12, "0")}`;
  simImages.set(name, image.bytes);
  simImages.set(`${name}_small`, small.bytes);
  sendJson(res, 200, { ok: true, localOnly: true, name, imageKey: `Activity/${name}.png` });
}

function handleRemoteImageFile(res, params) {
  const name = String(params.name ?? "");
  if (!/^[A-Za-z0-9_-]{1,96}$/.test(name)) {
    res.writeHead(400, { "Content-Type": "text/plain", "Cache-Control": "no-store" });
    res.end("Give an image name: letters, digits, _ and -.\n");
    return;
  }
  const bytes = simImages.get(name);
  if (!bytes) {
    res.writeHead(404, { "Content-Type": "text/plain", "Cache-Control": "no-store" });
    res.end("That image isn't saved on this hub.\n");
    return;
  }
  res.writeHead(200, { "Content-Type": "image/png", "Content-Length": bytes.length, "Cache-Control": "private, max-age=86400" });
  res.end(bytes);
}

const SIM_PAIR_MS = 3000;
const SIM_RF_SLOTS = 6;
let simRemotes = [];
let simRemoteModels = new Map(); // like codex_webui's remote_models.conf: the skin picked for a remote, by RFID, oldest first
let simRemotesPartial = false; // rf.info may lack a paired remote (hal leaves out a slot it got no answer for)
let simPairing = false;
let simNextRfid = 3000000001;
let simMultiRemote = false; // the multi-remote hal runs (bind-mounted)
// GET /api/config-ready (codex_webui.c: render_config_ready_json). The hub
// answers from the codexactivity worker's readiness report; POST /import of a
// bundle or resource list is refused with 503 until it is ready.
const SIM_CONFIG_READY = Object.freeze({ ready: true, reason: "ready", message: "" });
const SIM_READY_TARGETS = new Set(["bundle", "devices", "functions", "protocols", "activities", "maps", "automation"]);
let simConfigReady = { ...SIM_CONFIG_READY };
let simMultiEnabled = false; // multi_remote.conf says 1
let simHalSupported = true; // /usr/bin/hal is the stock 4.15.600 build
let simOffPendingUntil = 0; // like codex_webui's pending-restart guard: no pairing until then
let simRadioHung = false; // rf.info doesn't answer (a hung hal): off needs "force"
let simNightEnabled = false; // night_mode.conf says 1 (the 6.18 kernel's light driver)
let simNightSupported = true; // false: the stock kernel, no driver file (POST /api/sim/night-mode)
let simBleSupported = true; // false: stock kernel / no dongle (POST /api/sim/ble); gates "ble-devices"
let simBleEnabled = true; // usb_ble_dongle.conf ENABLED=1
let simBleBonds = []; // [{ address, addrType, secureConnections }]
let simUsbEthEnabled = false;
let simUsbEthSupported = true;
let simUsbEthEhciBound = false;
let simUsbEthAdapter = null; // null | { vidPid, product, supportedChip, carrier, ipv4 }
let simUsbEthForcedState = null; // null | { state, reason } (POST /api/sim/usb-eth)
/* How the cable is used (usb_eth.conf's WIFI_OFF and IP_* settings, and what
   the service found): set with POST /api/usb-eth, the rest with
   POST /api/sim/usb-eth. */
let simUsbEthWifiOff = false;
let simUsbEthIpMode = "dhcp";
let simUsbEthStatic = { address: "", netmask: "", gateway: "", dns: [] };
let simUsbEthSeparate = false; // the cable is on another network than the hub's gateway
let simUsbEthGatewayLost = false; // the gateway stopped answering through the cable
let simUsbEthNeedsRestart = false; // the running egress guard predates its Wi-Fi watchdog
let simUsbEthLanSince = 0; // when the cable began carrying local traffic
let simUsbWifiEnabled = false; // usb_wifi_dongle.conf ENABLED=1
let simUsbWifiSupported = true; // false: the stock 2.6.31 kernel (POST /api/sim/usb-wifi)
let simUsbWifiRadio = "builtin"; // "usb" while a dongle holds ath0
let simUsbWifiDriver = "";
let simUsbWifiChip = "";
let simUsbWifiCountry = "";
let simUsbEthRx = 0;
let simUsbEthTx = 0;
const SIM_USB_ETH_WIFI_OFF_MS = 1500; // the hub waits a minute (WIFI_OFF_AFTER)
const SIM_RESTART_MS = 4000;
const SIM_HAL_STOCK_MD5 = "a3fdd823440c43f36e235fe51c45f008";
const SIM_HAL_MULTI_MD5 = "cafdd7930309c7d74a6a41a87642f0c1";

function resetSimRemotes() {
  resetSimDiag();
  simRemotes = [
    { EquadID: "16414", SkinId: "", DeviceIndex: "1", RFID: "1000000001" },
    { EquadID: "16417", SkinId: "99", DeviceIndex: "2", RFID: "2000000001" }
  ];
  simRemoteModels = new Map();
  simRemotesPartial = false;
  simPairing = false;
  simMultiRemote = process.env.SIM_MULTI_REMOTE === "1";
  simMultiEnabled = simMultiRemote;
  simHalSupported = true;
  simOffPendingUntil = 0;
  simRadioHung = false;
  simNightEnabled = false;
  simNightSupported = true;
  simUsbEthEnabled = false;
  simUsbEthSupported = true;
  simUsbEthEhciBound = false;
  simUsbEthAdapter = null;
  simUsbEthForcedState = null;
  simUsbEthWifiOff = false;
  simUsbEthIpMode = "dhcp";
  simUsbEthStatic = { address: "", netmask: "", gateway: "", dns: [] };
  simUsbEthSeparate = false;
  simUsbEthGatewayLost = false;
  simUsbEthNeedsRestart = false;
  simUsbEthLanSince = 0;
  simUsbWifiEnabled = false;
  simUsbWifiSupported = true;
  simUsbWifiRadio = "builtin";
  simUsbWifiDriver = "";
  simUsbWifiChip = "";
  simUsbWifiCountry = "";
  simUsbEthRx = 0;
  simUsbEthTx = 0;
}

/* Remote setup diagnostics (GET and POST /api/remotes/diagnostics), like
   codex_webui's routes_remote_diag.c: the hub's saved setup, the paired
   remotes, a capture that runs for a while and a verdict. The sim plays a
   scenario (POST /api/sim/diagnostics {"scenario", "maxMs", "saved"}): the
   remote asks, syncs and ends, never asks, stops after the answer, and so on.
   The captured lines are made up and already masked. */
const SIM_DIAG_MAX_BYTES = 65536;
const SIM_DIAG_VERDICTS = {
  ready: ["The hub's setup looks right", "The hub holds everything a remote with a screen checks for. Start the 5 minute check, then lift the remote off its cradle for 15 seconds and set it back, to see what the remote does."],
  no_screen_remote: ["No remote with a screen is paired", "Only a remote with a screen asks the hub for its setup. Pair it from Remotes first, then run this check."],
  hub_state_invalid: ["The hub's saved setup is not valid", "The hub's setup mode is the text \"3\" instead of the number 3, and a remote needs the number 3. Attach this report to the GitHub issue: the hub's saved setup needs repair before a remote can finish setting up."],
  waiting: ["Waiting for the remote", "The check is running. Lift the remote off its powered cradle for 15 seconds, then set it back on the cradle near the hub."],
  waiting_for_sync: ["The remote asked; waiting for it to sync", "The remote asked the hub for its setup and the hub answered. Wait to see whether it starts to sync."],
  syncing: ["The remote is syncing", "The remote asked for its setup and has started to pull it from the hub. Wait for the check to finish."],
  never_asked: ["The remote never asked the hub for its setup", "During the check the hub saw no request from the remote. Make sure the cradle has power and the remote is close to the hub. Hold Off for about 15 seconds to restart the remote, then set it back on the cradle and run the check again."],
  stopped_before_sync: ["The hub answered, then the remote stopped", "The remote asked for its setup and the hub answered, but the remote did not start to sync. Keep the remote close to the hub, hold Off for about 15 seconds to restart it, then set it back on the cradle and run the check again."],
  account_conflict: ["The remote and the hub disagree about the account", "The hub's discovery server is not the stock address. A remote with a screen refuses a hub that does not match what it was set up with, and shows \"An account conflict between your Harmony Remote and hub has been detected.\" Factory reset the remote: hold Off and Menu together for about 20 seconds until the reset screen, restart it with the 15 second Off hold, pair it again, then set it on the charger."],
  unchanged_no_sync: ["The remote was told nothing changed, so it didn't sync", "The hub answered the remote's state check with \"not changed\" (304), so the remote fetched nothing. That answer is right only if the remote really has the hub's current version; if you have just changed the background or the activities, the remote believes it is up to date even though it never finished fetching. Do not factory reset the remote for this. Change the background again (or save the activities again), then put the remote back on its cradle near the hub and let it sync."],
  fetch_failed: ["Something failed while the remote set up", "The hub could not answer the remote's request for ContentUser. Attach this report to the GitHub issue so the missing item can be added."],
  sync_unfinished: ["The sync started but did not finish", "The remote began to pull its setup from the hub and then stopped before it ended the sync. Restart the remote with the 15 second Off hold and set it back on the cradle. Attach this report if it happens again."],
  completed: ["Setup and sync completed", "The remote asked the hub for its setup, received it and finished syncing. If the remote's screen still shows the setup screen, hold Off for about 15 seconds to restart it."],
};
/* What each scenario has happened by each second of the capture. */
const SIM_DIAG_SCRIPTS = {
  completed: [[0, "asked"], [1, "answered"], [2, "sync"], [3, "end"]],
  never_asked: [],
  stopped_before_sync: [[0, "asked"], [1, "answered"]],
  unchanged_no_sync: [[0, "asked"], [1, "answered"], [2, "unchanged"]],
  account_conflict: [[0, "asked"], [1, "conflict"]],
  fetch_failed: [[0, "asked"], [1, "answered"], [2, "sync"], [2, "fail"]],
  sync_unfinished: [[0, "asked"], [1, "answered"], [2, "sync"]],
};
const SIM_DIAG_LINES = {
  asked: "Dec 11 09:15:02.105 hubhost user.notice luaworks[326]: cs.c.engine [33]: processMessage(req): [ transport: ltcp ] [ id: 3 ] [ cmd: setup.account?getProvisionInfo ]",
  answered: "Dec 11 09:15:02.109 hubhost user.notice luaworks[326]: cs.netservicestarter [33]: codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200",
  conflict: "Dec 11 09:15:02.402 hubhost user.notice luaworks[326]: cs.netservicestarter [33]: codexactivity: statedigest ltcp mode=3 accountId=present discoveryServer=custom isSetupComplete=true replyCode=200",
  unchanged: "Dec 11 09:15:02.402 hubhost user.notice luaworks[326]: cs.netservicestarter [33]: codexactivity: statedigest ltcp digest=absent replyCode=304",
  sync: "Dec 11 09:15:03.300 hubhost user.notice luaworks[326]: cs.netservicestarter [33]: codex offline guard served local resource ActivityList",
  fail: "Dec 11 09:15:03.420 hubhost user.notice luaworks[326]: cs.netservicestarter [33]: codex offline guard could not serve local resource ContentUser",
  end: "Dec 11 09:15:05.001 hubhost user.notice luaworks[326]: cs.netservicestarter [33]: codex offline guard acknowledged local-only sync setup.sync?end",
};
/* #278: mode 2 (Extender), like remote_diag.c's classifier and route. */
const SIM_MODE2_BACKUP = "preferences.mode2.bak";
const SIM_MODE2_FIRST = "The hub's setup mode is 2 (a hub set up as an Extender), and a remote needs the number 3.";
const SIM_MODE2_OFFER = ` Repair hub setup saves a copy of the hub's setup file as ${SIM_MODE2_BACKUP}, changes the mode from 2 to 3 and restarts the hub once. Your account, remotes, devices and activities are not changed.`;
const SIM_MODE2_BLOCKER_OFF = " Turn the cloud blocker on in Settings, System first: with it off, mode 3 would make the hub try Logitech's servers. Then run this check again to repair the hub's setup.";
const SIM_MODE2_REPAIR = {
  kind: "mode2",
  available: true,
  backup: SIM_MODE2_BACKUP,
  steps: [
    `Save a copy of the hub's setup file as ${SIM_MODE2_BACKUP}.`,
    "Change the setup mode in that file from 2 to 3.",
    "Restart the hub once. It is back in about two minutes.",
  ],
  keeps: "Your account, remotes, devices and activities are not changed.",
};
let simDiag;

function resetSimDiag() {
  simDiag = {
    scenario: "completed",
    maxMs: Number(process.env.SIM_DIAG_MAX_MS) || 8000,
    saved: { mode: "number3", accountId: "present", discoveryServer: "stock", isSetupComplete: "true", contextPresent: true, contextIndexed: true, setupSessionType0: "yes", cloudBlocker: true },
    /* After "Repair hub setup" the sim hub is "down" for this long, like the
       hub while it restarts (POST /api/sim/diagnostics {"restartMs"}). */
    restartMs: 0,
    downUntil: 0,
    repairs: 0,
    startedAt: 0,
    endedAt: 0,
    result: "idle",
  };
}
resetSimDiag();

function simDiagElapsedMs() {
  if (!simDiag.startedAt) return 0;
  return (simDiag.result === "running" ? Date.now() : simDiag.endedAt) - simDiag.startedAt;
}

/* A running capture ends by itself at its limit, as the hub's does, and a
   second after the remote ends its sync (REMOTE_DIAG_DONE_GRACE_MS). */
function simDiagTick() {
  if (simDiag.result !== "running") return;
  const end = (SIM_DIAG_SCRIPTS[simDiag.scenario] ?? []).find(([, what]) => what === "end");
  const doneAt = end ? Math.min(simDiag.maxMs, end[0] * 1000 + 1000) : Infinity;
  const elapsed = Date.now() - simDiag.startedAt;
  if (elapsed >= doneAt && end) {
    simDiag.result = "done";
    simDiag.endedAt = simDiag.startedAt + doneAt;
  } else if (elapsed >= simDiag.maxMs) {
    simDiag.result = "timeout";
    simDiag.endedAt = simDiag.startedAt + simDiag.maxMs;
  }
}

function simDiagEvents() {
  const seconds = simDiagElapsedMs() / 1000;
  const done = (simDiag.scenario === "none" ? [] : SIM_DIAG_SCRIPTS[simDiag.scenario] ?? []).filter(([at]) => at <= seconds).map(([, what]) => what);
  return new Set(done);
}

function simDiagVerdict() {
  const s = simDiag.saved;
  let code;
  const running = simDiag.result === "running";
  const events = simDiagEvents();
  const screens = simRemotes.filter((r) => r.EquadID === "16417").length;
  if (events.has("end")) code = "completed";
  else if (s.mode !== "number3" || s.isSetupComplete !== "true" || !s.contextPresent || !s.contextIndexed || s.setupSessionType0 !== "yes") code = "hub_state_invalid";
  else if (events.has("conflict")) code = "account_conflict";
  else if (s.accountId !== "present" || s.discoveryServer !== "stock") code = "account_conflict";
  else if (events.has("fail")) code = "fetch_failed";
  else if (simDiag.result === "idle") code = screens ? "ready" : "no_screen_remote";
  else if (!events.has("asked")) code = running ? "waiting" : "never_asked";
  else if (events.has("sync")) code = running ? "syncing" : "sync_unfinished";
  else if (events.has("unchanged")) code = running ? "waiting_for_sync" : "unchanged_no_sync";
  else code = running ? "waiting_for_sync" : "stopped_before_sync";
  const [title, detail] = SIM_DIAG_VERDICTS[code];
  if (code === "hub_state_invalid" && s.mode === "number2") {
    const extra = [
      s.isSetupComplete === "false" ? " The hub says its setup is not complete, so a remote will not sync." : "",
      !s.contextPresent ? " The hub's Context file is missing." : "",
    ].join("");
    const base = SIM_MODE2_FIRST + extra.replace(/^ /, " ");
    return s.cloudBlocker
      ? { code, title, detail: base + SIM_MODE2_OFFER, repair: SIM_MODE2_REPAIR }
      : { code, title, detail: base + SIM_MODE2_BLOCKER_OFF, repair: { kind: "mode2", available: false, reason: "cloud_blocker_off" } };
  }
  return { code, title, detail };
}

function simDiagBody(withLines, extra = {}) {
  simDiagTick();
  const s = simDiag.saved;
  const running = simDiag.result === "running";
  const events = simDiagEvents();
  const lines = ["asked", "answered", "conflict", "unchanged", "sync", "fail", "end"].filter((e) => events.has(e)).map((e) => SIM_DIAG_LINES[e]);
  const elapsed = Math.min(300, Math.round(simDiagElapsedMs() / 1000));
  const paired = simRemotes.map((r) => ({ slot: Number(r.DeviceIndex), equadId: r.EquadID, skinId: r.SkinId }));
  const body = {
    ok: true,
    ...extra,
    api: 1,
    melodious: "2.6.0-rc1",
    firmware: "SIMULATED HUB",
    hub: { uptimeSeconds: 253, memTotalKb: 32768, memFreeKb: 9216, memAvailableKb: 12288, restartedRecently: true },
    checks: {
      remotes: running
        ? { read: false, pairingOpen: false, skipped: true }
        : simPairing
          ? { read: false, pairingOpen: true }
          : { read: true, pairingOpen: false, paired, screenRemotes: paired.filter((p) => p.equadId === "16417").length },
      multiRemote: { enabled: simMultiEnabled, active: simMultiRemote },
      twoScreen: "off",
      preferences: { read: true, mode: s.mode, accountId: s.accountId, discoveryServer: s.discoveryServer },
      statedigest: { read: true, isSetupComplete: s.isSetupComplete, mode: s.mode, accountId: s.accountId, discoveryServer: s.discoveryServer },
      context: { present: s.contextPresent, indexed: s.contextIndexed, setupSessionType0: s.setupSessionType0 },
    },
    capture: {
      state: simDiag.result,
      startedAt: Math.round(simDiag.startedAt / 1000),
      elapsedSeconds: elapsed,
      maxSeconds: 300,
      remainingSeconds: running ? Math.max(0, Math.round((simDiag.maxMs - simDiagElapsedMs()) / 1000)) : 0,
      bytes: lines.join("\n").length,
      maxBytes: SIM_DIAG_MAX_BYTES,
      lines: lines.length,
      markerSeen: simDiag.result !== "idle",
    },
    events: {
      asked: events.has("asked"), answered: events.has("answered"), syncStarted: events.has("sync"),
      syncEnded: events.has("end"), failed: events.has("fail") ? 1 : 0, linkLoss: 0, linkEstablished: 0,
      digestReply: events.has("conflict") ? 200 : events.has("unchanged") ? 304 : 0,
      digestUnchanged: events.has("unchanged"),
    },
    verdict: simDiagVerdict(),
  };
  if (withLines) body.lines = lines;
  return body;
}

function handleDiagGet(res, urlPath) {
  if (Date.now() < simDiag.downUntil) {
    res.socket?.destroy();
    return;
  }
  const body = simDiagBody(/[?&]lines=1(&|$)/.test(urlPath));
  /* A hub that restarted a moment ago, as the real one reports itself. */
  if (simDiag.repairs > 0) body.hub = { ...body.hub, uptimeSeconds: 12, restartedRecently: true };
  sendJson(res, 200, body);
}

/* POST {"action":"repair_hub_setup","confirm":true}: refuses like the hub and,
   on success, holds mode 3 with the setup seeded, as the hub is after the restart. */
function simDiagRepair(res, params) {
  const s = simDiag.saved;
  if (jsonTopToken(params.__raw, "confirm") !== "true") {
    sendJson(res, 400, { ok: false, error: 'Repair hub setup changes the hub\'s setup file and restarts the hub, so it needs {"confirm":true}.' });
    return;
  }
  if (s.mode !== "number2") {
    sendJson(res, 409, { ok: false, error: "The hub's setup mode is not the number 2, so there is nothing to repair here and nothing was changed." });
    return;
  }
  if (!s.cloudBlocker) {
    sendJson(res, 409, { ok: false, error: "The cloud blocker is off. Turn it on in Settings, System first: with it off, mode 3 would make the hub try Logitech's servers. Nothing was changed." });
    return;
  }
  Object.assign(s, { mode: "number3", isSetupComplete: "true", contextPresent: true, contextIndexed: true, setupSessionType0: "yes" });
  simDiag.repairs += 1;
  simDiag.downUntil = Date.now() + simDiag.restartMs;
  sendJson(res, 200, {
    ok: true, action: "repair_hub_setup", repaired: true, backup: SIM_MODE2_BACKUP, rebooting: true,
    message: `The hub's setup mode is now 3 and a copy of the old file is kept as ${SIM_MODE2_BACKUP}. The hub is restarting and is back in about two minutes.`,
  });
}

function handleDiagSet(res, params) {
  const action = jsonTopToken(params.__raw, "action");
  const restart = jsonTopToken(params.__raw, "restart") === "true";
  simDiagTick();
  if (action === '"repair_hub_setup"') {
    simDiagRepair(res, params);
  } else if (action === '"start"') {
    const running = simDiag.result === "running";
    if (!running || restart) {
      simDiag.result = "running";
      simDiag.startedAt = Date.now();
      simDiag.endedAt = 0;
    }
    sendJson(res, 200, simDiagBody(false, { action: "start", started: !running || restart, alreadyRunning: running && !restart }));
  } else if (action === '"stop"') {
    if (simDiag.result === "running") {
      simDiag.result = "stopped";
      simDiag.endedAt = Date.now();
    }
    sendJson(res, 200, simDiagBody(false, { action: "stop" }));
  } else {
    sendJson(res, 400, { ok: false, error: 'Send {"action":"start"} or {"action":"stop"} (and "restart": true to start over), or {"action":"repair_hub_setup","confirm":true}.' });
  }
}

/* The raw text of a top-level JSON member's value, like codex_webui's
   json_top_member(): the first top-level match, ignoring keys nested in
   objects or arrays and anything inside strings; null when absent. */
function jsonTopToken(raw, key) {
  const text = String(raw ?? "");
  let depth = 0;
  let i = text.search(/\S/);
  if (i < 0 || text[i] !== "{") return null;
  for (; i < text.length; i++) {
    const ch = text[i];
    if (ch === '"') {
      const start = ++i;
      while (i < text.length && text[i] !== '"') i += text[i] === "\\" ? 2 : 1;
      if (i >= text.length) return null;
      if (depth === 1 && text.slice(start, i) === key) {
        const rest = text.slice(i + 1).match(/^\s*:\s*([^,}\]]*)/);
        if (rest) return rest[1].trim();
      }
    } else if (ch === "{" || ch === "[") {
      depth++;
    } else if (ch === "}" || ch === "]") {
      if (--depth === 0) return null;
    }
  }
  return null;
}

/* GET /api/multi-remote, like codex_webui's render_multi_remote_json(). */
/* GET /api/night-mode, like codex_webui's render_night_mode_json(). */
function simNightState() {
  return { ok: true, supported: simNightSupported, enabled: simNightSupported && simNightEnabled, findSupported: simNightSupported }

function simBleEnableState() {
  return { ok: true, supported: simBleSupported, enabled: simBleSupported && simBleEnabled, bound: simBleSupported && simBleEnabled };
}

function simBleStatus() {
  return {
    ok: true, hci: 1, bound: simBleSupported && simBleEnabled,
    synced: simBleSupported && simBleEnabled, bonds: simBleBonds.length,
    hogpAdvertising: false, hogpConnected: false, lastError: "", port: 8098
  };
};
}

/* POST /api/night-mode, like render_night_mode_set_json(): {"enabled": true|false}; a hub
   without the driver refuses with 409. */
function handleNightModeSet(res, params) {
  if (typeof params.enabled !== "boolean") {
    sendError(res, 400, 'Send {"enabled": true|false}.');
    return;
  }
  if (!simNightSupported) {
    sendError(res, 409, "Night mode needs the newer hub kernel.");
    return;
  }
  simNightEnabled = params.enabled;
  logEvent({ kind: "night-mode", message: `Night mode ${params.enabled ? "on" : "off"}` });
  sendJson(res, 200, simNightState());
}

/* GET /api/usb-wifi, like codex_webui's render_usb_wifi_json(). */
function simUsbWifiState() {
  return {
    ok: true,
    supported: simUsbWifiSupported,
    enabled: simUsbWifiSupported && simUsbWifiEnabled,
    radio: simUsbWifiRadio === "usb" ? "usb" : "builtin",
    driver: simUsbWifiDriver,
    chip: simUsbWifiChip,
    country: simUsbWifiCountry
  };
}

/* POST /api/usb-wifi, like render_usb_wifi_set_json(): {"enabled": true|false};
   a stock hub refuses with 409 and never saves the setting. */
function handleUsbWifiSet(res, params) {
  if (typeof params.enabled !== "boolean") {
    sendError(res, 400, 'Send {"enabled": true|false}.');
    return;
  }
  if (!simUsbWifiSupported) {
    sendError(res, 409, "External USB Wi-Fi needs the newer hub kernel.");
    return;
  }
  simUsbWifiEnabled = params.enabled;
  if (params.enabled && !simUsbWifiDriver) {
    simUsbWifiRadio = "usb";
    simUsbWifiDriver = "mt76x0u";
    simUsbWifiChip = "MT7610U";
  }
  if (!params.enabled) simUsbWifiRadio = "builtin";
  logEvent({ kind: "usb-wifi", message: `External USB Wi-Fi ${params.enabled ? "on" : "off"}` });
  sendJson(res, 200, simUsbWifiState());
}

function simMultiRemoteState() {
  const halMd5 = simMultiRemote ? SIM_HAL_MULTI_MD5 : simHalSupported ? SIM_HAL_STOCK_MD5 : "0123456789abcdef0123456789abcdef";
  const supported = simMultiRemote || simHalSupported;
  return {
    ok: true, enabled: simMultiEnabled, active: simMultiRemote, supported, halMd5,
    stockMd5: SIM_HAL_STOCK_MD5, patchedMd5: SIM_HAL_MULTI_MD5,
    reason: supported ? "" : `This hub's hal is not the build the multi-remote change was made for, so it can't be turned on safely. Its MD5 is ${halMd5}; the change needs the Harmony Hub firmware 4.15.600 hal, MD5 ${SIM_HAL_STOCK_MD5}.`
  };
}

/* POST /api/multi-remote: the sim "restarts" for a few seconds, then runs the new hal. */
function handleMultiRemoteSet(res, params) {
  const token = jsonTopToken(params.__raw, "enabled");
  if (token !== "true" && token !== "false") {
    sendJson(res, 400, { ok: false, error: 'Send {"enabled": true} or {"enabled": false}.' });
    return;
  }
  const forceToken = jsonTopToken(params.__raw, "force");
  if (forceToken !== null && forceToken !== "true" && forceToken !== "false") {
    sendJson(res, 400, { ok: false, error: 'Send {"enabled": true} or {"enabled": false} (and optionally "force": true to turn it off).' });
    return;
  }
  params = { ...params, enabled: token === "true" };
  // Like the hub: "force" (off only) skips the pairing and slot-table checks.
  const force = forceToken === "true" && !params.enabled;
  const state = simMultiRemoteState();
  if (params.enabled && !state.supported) {
    sendJson(res, 409, { ok: false, error: state.reason, halMd5: state.halMd5 });
    return;
  }
  if (!params.enabled && !force && simPairing) {
    // Like the hub: the slot table can't be vouched for while a window is open.
    sendJson(res, 409, { ok: false, error: "A pairing window is open on the hub. Try again when it closes." });
    return;
  }
  if (!params.enabled && !force && simRadioHung) {
    sendJson(res, 502, { ok: false, error: "The hub's radio didn't list its paired remotes, so the setting wasn't changed." });
    return;
  }
  if (!params.enabled && !force) {
    const counts = {};
    for (const r of simRemotes) if (["16414", "16422", "16423"].includes(r.EquadID)) (counts[r.EquadID] ??= []).push(r.DeviceIndex);
    const dups = Object.entries(counts).filter(([, slots]) => slots.length > 1).map(([id, slots]) => `${id} (slots ${slots.join(", ")})`).join("; ");
    if (dups) {
      sendJson(res, 409, { ok: false, duplicates: dups, error: `More than one remote of the same model is paired (EquadID ${dups}). The hub's stock software can't run two of one model, so unpair the extra ones first.` });
      return;
    }
  }
  simMultiEnabled = params.enabled;
  const rebooting = simMultiRemote !== params.enabled;
  if (rebooting && !params.enabled) simOffPendingUntil = Date.now() + SIM_RESTART_MS;
  if (rebooting) setTimeout(() => { simMultiRemote = simMultiEnabled; }, SIM_RESTART_MS);
  logEvent({ kind: "multi-remote", message: `Multiple remotes of one model ${params.enabled ? "on" : "off"}${rebooting ? " (restarting)" : ""}` });
  sendJson(res, 200, { ok: true, enabled: params.enabled, rebooting, ...(force ? { forced: true } : {}) });
}

/* GET /api/usb-eth, like codex_webui's render_usb_eth_json(). */
function simUsbEthState() {
  const kernel = simUsbEthSupported ? "2.6.31-g89d565c" : "2.6.31-other";
  const dev = simUsbEthEhciBound && simUsbEthAdapter ? simUsbEthAdapter : null;
  const boundIface = simUsbEthEnabled && dev && dev.supportedChip !== false ? "eth0" : "";
  const carrier = Boolean(boundIface && dev.carrier !== false);
  const isStatic = simUsbEthIpMode === "static";
  let ipv4 = "";
  if (carrier) {
    if (isStatic) ipv4 = simUsbEthStatic.address;
    else ipv4 = String(dev.ipv4 || (simUsbEthSeparate ? "10.0.0.55" : "192.168.1.55"));
  }
  /* Enabled is not operational: mirror the hub's state names. */
  let state = "platform_absent";
  let reason = "";
  if (simUsbEthEnabled) {
    if (simUsbEthForcedState) {
      state = simUsbEthForcedState.state;
      reason = simUsbEthForcedState.reason || "";
    } else if (!simUsbEthEhciBound) state = "platform_unbound";
    else if (!dev) state = "adapter_absent";
    else if (dev.supportedChip === false) state = "adapter_unsupported";
    else if (!carrier) state = "awaiting_carrier_dhcp";
    else if (simUsbEthGatewayLost && !simUsbEthSeparate) {
      state = "gateway_unreachable";
      reason = "gateway_lost";
    } else state = "operational";
  } else if (simUsbEthEhciBound) {
    state = "bus_ready";
  }
  const operational = state === "operational";
  // Like use_cable(): on the gateway's network the cable carries local traffic.
  const carriesLan = operational && !simUsbEthSeparate;
  if (!carriesLan) simUsbEthLanSince = 0;
  else if (!simUsbEthLanSince) simUsbEthLanSince = Date.now();
  if (operational) {
    simUsbEthRx += 6144;
    simUsbEthTx += 3072;
  }
  const router = !ipv4 ? null : isStatic ? simUsbEthStatic.gateway || null : ipv4.replace(/\.\d+$/, ".1");
  // Like manage_wifi(): off once the cable has carried local traffic a while, never without the guard's watchdog.
  const wifiSuspended = carriesLan && simUsbEthWifiOff && !simUsbEthNeedsRestart &&
    Date.now() - simUsbEthLanSince >= SIM_USB_ETH_WIFI_OFF_MS;
  return {
    ok: true,
    enabled: simUsbEthEnabled,
    supported: simUsbEthSupported,
    kernel,
    ehciBound: simUsbEthEhciBound,
    platformRegistered: simUsbEthEhciBound,
    operational,
    state,
    reason,
    routeMode: operational ? "metric" : "",
    driverLoaded: Boolean(simUsbEthEnabled && simUsbEthSupported && dev && dev.supportedChip !== false),
    gadgetLoaded: false,
    usbDevice: dev ? String(dev.vidPid || "0bda:8152") : "",
    usbProduct: dev ? String(dev.product || "USB 10/100 LAN") : "",
    ifname: boundIface,
    carrier,
    ipv4,
    speedMbps: carrier ? Number(dev.speedMbps || 100) : null,
    fullDuplex: carrier ? dev.fullDuplex !== false : null,
    netmask: ipv4 ? (isStatic ? simUsbEthStatic.netmask : "255.255.255.0") : null,
    router,
    dns: ipv4 && isStatic && simUsbEthStatic.dns.length ? [...simUsbEthStatic.dns] : ["192.168.1.1"],
    ipMode: simUsbEthIpMode,
    staticConfig: { ...simUsbEthStatic, dns: [...simUsbEthStatic.dns] },
    separateNetwork: operational && simUsbEthSeparate,
    gatewayUnreachable: state === "gateway_unreachable",
    wifiIp: "192.168.1.50",
    wifiOff: simUsbEthWifiOff,
    wifiSuspended,
    wifiNeedsRestart: simUsbEthWifiOff && simUsbEthNeedsRestart,
    wifiOffBlocked: null, // "noRouter" on the hub: cloud blocker off and no default route through the cable
    rxBytes: boundIface ? simUsbEthRx : null,
    txBytes: boundIface ? simUsbEthTx : null,
    lanInterface: carriesLan ? boundIface : "ath0"
  };
}

/* The network an address is on: address AND mask, like the hub's connected route. */
function simNetworkOf(ip, mask) {
  const a = ip.split(".").map(Number);
  const m = (mask || "255.255.255.0").split(".").map(Number);
  return a.map((x, i) => x & m[i]).join(".");
}

/* GET /api/network-overview, like codex_webui's render_network_overview_json(). */
function simNetworkOverview() {
  const st = simUsbEthState();
  const lan = st.lanInterface;
  const route = (destination, gateway, netmask, metric, iface) =>
    ({ destination, gateway, netmask, flags: gateway === "0.0.0.0" ? "U" : "UG", metric, interface: iface });
  const routes = [];
  if (st.ifname && st.ipv4) routes.push(route(simNetworkOf(st.ipv4, st.netmask), "0.0.0.0", st.netmask, 0, st.ifname));
  // The Wi-Fi subnet route is demoted while the cable carries local traffic.
  routes.push(route("192.168.1.0", "0.0.0.0", "255.255.255.0", lan === "ath0" ? 0 : 20, "ath0"));
  for (const [net, mask] of [["192.168.0.0", "255.255.0.0"], ["172.16.0.0", "255.240.0.0"], ["10.0.0.0", "255.0.0.0"]]) {
    routes.push(route(net, "192.168.1.1", mask, 0, lan));
  }
  routes.push(route("224.0.0.0", "0.0.0.0", "240.0.0.0", 0, lan));
  return {
    ok: true,
    available: true,
    wifi: {
      interface: "ath0", ip: "192.168.1.50", netmask: "255.255.255.0", mac: "00:04:20:00:00:01", up: true,
      rxBytes: 18247694, txBytes: 6943236, rxErrors: 0, txErrors: 0,
      ssid: "Home", state: st.wifiSuspended ? "DISCONNECTED" : "COMPLETED", bssid: "00:11:22:33:44:55",
      security: "WPA2-PSK", cipher: "CCMP", standard: "802.11ng", frequencyGhz: "2.412", bitRate: "72.2 Mb/s",
      quality: "82/94", signalDbm: -66, noiseDbm: -95, txPowerDbm: 11, suspended: st.wifiSuspended,
      radio: simUsbWifiState().radio, driver: simUsbWifiDriver, chip: simUsbWifiChip
    },
    wired: st.ifname ? {
      interface: st.ifname, ip: st.ipv4 || null, netmask: st.netmask, mac: "02:00:00:aa:bb:cc", up: true, carrier: st.carrier,
      rxBytes: st.rxBytes, txBytes: st.txBytes, rxErrors: 0, txErrors: 0,
      speedMbps: st.speedMbps, fullDuplex: st.fullDuplex, mode: st.ipMode
    } : null,
    routes,
    dns: st.dns,
    lanInterface: lan,
    gateway: "192.168.1.1",
    cloudBlocker: true,
    usbWifi: { enabled: simUsbWifiState().enabled, supported: simUsbWifiSupported, radio: simUsbWifiState().radio, driver: simUsbWifiDriver, country: simUsbWifiCountry }
  };
}

/* POST /api/usb-eth, like codex_webui's render_usb_eth_set_json(): any of
   "enabled" and "wifiOff" (top-level true/false) and "ipMode" ("dhcp", or
   "static" with plain-string "address", "netmask", "gateway", "dns1",
   "dns2"). Switching to DHCP keeps the static values, for the form. */
function handleUsbEthSet(res, params) {
  const token = jsonTopToken(params.__raw, "enabled");
  const wifiToken = jsonTopToken(params.__raw, "wifiOff");
  const modeToken = jsonTopToken(params.__raw, "ipMode");
  const notBool = (t) => t !== null && t !== "true" && t !== "false";
  if ((token === null && wifiToken === null && modeToken === null) || notBool(token) || notBool(wifiToken) ||
      (modeToken !== null && modeToken !== '"dhcp"' && modeToken !== '"static"')) {
    sendJson(res, 400, { ok: false, error: 'Send {"enabled": true|false}, {"wifiOff": true|false} and/or {"ipMode": "dhcp"|"static", ...}.' });
    return;
  }
  let fields = null;
  if (modeToken === '"static"') {
    fields = {};
    for (const key of ["address", "netmask", "gateway", "dns1", "dns2"]) {
      const raw = jsonTopToken(params.__raw, key);
      if (raw !== null && (!/^"[^"\\]*"$/.test(raw) || raw.length > 21)) {
        sendJson(res, 400, { ok: false, error: "Address fields must be plain strings.", field: key });
        return;
      }
      fields[key] = raw === null ? "" : raw.slice(1, -1);
    }
    const problem = validateStatic(fields);
    if (problem) {
      sendJson(res, 400, { ok: false, error: problem.message, field: problem.field });
      return;
    }
  }
  const want = token === null ? null : token === "true";
  if (want && !simUsbEthSupported) {
    sendJson(res, 409, {
      ok: false,
      error: "This hub's kernel is not the build USB Ethernet was made for (2.6.31-g89d565c).",
      kernel: "2.6.31-other"
    });
    return;
  }
  if (wifiToken !== null) simUsbEthWifiOff = wifiToken === "true";
  if (fields) {
    simUsbEthIpMode = "static";
    simUsbEthStatic = { address: fields.address, netmask: fields.netmask, gateway: fields.gateway, dns: [fields.dns1, fields.dns2].filter(Boolean) };
  } else if (modeToken === '"dhcp"') {
    simUsbEthIpMode = "dhcp";
  }
  if (want !== null) {
    simUsbEthEnabled = want;
    simUsbEthForcedState = null;
    if (want) simUsbEthEhciBound = true; // Like the hub: stop leaves EHCI registered.
    logEvent({ kind: "usb-eth", message: `USB Ethernet ${want ? "on" : "off"}` });
  }
  sendJson(res, 200, simUsbEthState());
}

/* Activity time restrictions, like codex_webui's /api/activity-restrictions:
   activity id -> its windows; an activity with none has no entry. */
let simRestrictions = {};

function handleRestrictionsSet(res, params) {
  const activityId = typeof params.activityId === "string" ? params.activityId : "";
  if (!isRestrictableId(activityId)) {
    sendJson(res, 400, { ok: false, error: "Give the activity's id." });
    return;
  }
  const { windows, error } = normalizeWindows(params.windows);
  if (error) {
    sendJson(res, 400, { ok: false, error });
    return;
  }
  const next = { ...simRestrictions };
  if (windows.length) {
    if (!(activityId in next) && Object.keys(next).length >= MAX_ACTIVITIES) {
      sendJson(res, 409, { ok: false, error: `Up to ${MAX_ACTIVITIES} activities can have time restrictions.` });
      return;
    }
    next[activityId] = windows;
  } else {
    delete next[activityId];
  }
  simRestrictions = next;
  logEvent({ kind: "restrictions", message: `Time restrictions for activity ${activityId}: ${windows.length || "none"}` });
  sendJson(res, 200, { ok: true, activities: simRestrictions });
}

function simRfInfo() {
  return JSON.stringify({
    id: 1,
    data: { EquadID: "34827", RFID: "9000000001", Devices: simRemotes, DeviceCount: simRemotes.length },
    code: 200
  });
}

/* POST /api/remote-model, like codex_webui's render_remote_model_set_json(). */
function handleRemoteModelSet(res, params) {
  const token = jsonTopToken(params.__raw, "skinId");
  const skin = token !== null && /^-?\d+$/.test(token) ? Number(token) : -1;
  const { rfid } = params;
  if ((skin !== 0 && !SCREEN_SKIN_IDS.includes(skin)) || typeof rfid !== "string" || rfid.length > 15) {
    sendJson(res, 400, { ok: false, error: 'Send the remote\'s "rfid" and its "skinId": 99, 100, 102, 105, 108, 111 or 112, or 0 for automatic.' });
    return;
  }
  if (simPairing) {
    sendJson(res, 409, { ok: false, pairing: true, error: "A pairing window is already open on the hub." });
    return;
  }
  if (simRadioHung) {
    sendJson(res, 502, { ok: false, error: "The hub's radio didn't list its paired remotes, so the model wasn't changed." });
    return;
  }
  const remote = simRemotes.find((r) => r.RFID === rfid);
  if (!remote) {
    sendJson(res, 404, { ok: false, error: "The hub's radio doesn't list that remote now, so its model wasn't changed." });
    return;
  }
  if (remote.EquadID !== "16417") {
    sendJson(res, 409, { ok: false, error: "Only a remote with a screen has a model to set." });
    return;
  }
  if (skin && !simRemoteModels.has(rfid) && simRemoteModels.size === SIM_RF_SLOTS) {
    // Like save_remote_model(): it replaces the oldest whose remote isn't paired, if the list is sure to have every paired one.
    const gone = simRemotesPartial ? undefined : [...simRemoteModels.keys()].find((id) => !simRemotes.some((r) => r.RFID === id));
    if (!gone) {
      sendJson(res, 502, { ok: false, error: "Six remotes already have a model, and the hub couldn't tell which of them are still paired, so the model wasn't changed. Try again." });
      return;
    }
    simRemoteModels.delete(gone);
  }
  simRemoteModels.delete(rfid);
  if (skin) simRemoteModels.set(rfid, String(skin));
  logEvent({ kind: "remote-model", message: `Remote in slot ${remote.DeviceIndex} set to ${skin ? `skin ${skin}` : "automatic"}` });
  sendJson(res, 200, { ok: true, modelOverrides: Object.fromEntries(simRemoteModels), reply: simRfInfo() });
}

async function handleRemotePair(res, params) {
  if (simPairing) {
    sendJson(res, 409, { ok: false, pairing: true, error: "A pairing window is already open on the hub." });
    return;
  }
  if (Date.now() < simOffPendingUntil) {
    sendJson(res, 409, { ok: false, restarting: true, error: "The hub is about to restart to turn off multiple remotes of one model. Pair the remote after it restarts." });
    return;
  }
  const seconds = Math.min(120, Math.max(10, Number(params.seconds) || 60));
  const before = simRfInfo();
  simPairing = true;
  const started = Date.now();
  await new Promise((resolve) => setTimeout(resolve, SIM_PAIR_MS));
  const used = new Set(simRemotes.map((r) => r.DeviceIndex));
  let slot = 1;
  while (used.has(String(slot))) slot += 1;
  if (slot > SIM_RF_SLOTS) {
    simPairing = false;
    sendJson(res, 200, {
      ok: true, seconds, elapsedMs: Date.now() - started, pairCode: 500, multiRemote: simMultiRemote,
      pair: JSON.stringify({ id: 1, code: 500, msg: "all slots used" }), before, after: simRfInfo()
    });
    return;
  }
  const joined = { EquadID: "16414", SkinId: "", DeviceIndex: String(slot), RFID: String(simNextRfid++) };
  if (!simMultiRemote || joined.EquadID === "16417" || joined.EquadID === "16420") {
    simRemotes = simRemotes.filter((r) => r.EquadID !== joined.EquadID);
  }
  simRemotes.push(joined);
  simRemotes.sort((a, b) => Number(a.DeviceIndex) - Number(b.DeviceIndex));
  simPairing = false;
  logEvent({ kind: "remote-pair", message: `Smart Control paired in slot ${slot}` });
  sendJson(res, 200, {
    ok: true,
    seconds,
    elapsedMs: Date.now() - started,
    pairCode: 200,
    multiRemote: simMultiRemote,
    pair: JSON.stringify({ id: 1, data: { ...joined }, code: 200 }),
    before,
    after: simRfInfo()
  });
}

// safe_label(): non-empty, no control characters, no '"' or backslash. It
// has no length limit of its own: form_value() already cut the field to its
// buffer (formFields below).
const safeLabel = (value) => isSafeLabel(value, Infinity);

// The /ir/* and test-learned buffers in codex_webui.c (form_value copies at
// most size - 1 bytes).
const FORM_SIZES = {
  deviceId: 64,
  name: 128,
  oldName: 128,
  command: 128,
  manufacturer: 128,
  model: 128,
  type: 80,
  mode: 32,
  protocol: 32,
  nec: 64,
  keycode: 512,
  raw: 2048
};

function formFields(params) {
  const out = { ...params };
  for (const [key, size] of Object.entries(FORM_SIZES)) {
    if (key in out) out[key] = String(out[key] ?? "").slice(0, size - 1);
  }
  return out;
}

/* Network Android/Google TVs (codex_androidtv). A pretend TV is on the network;
   pairing walks preparing → connecting → code, and the code is SIM_ANDROIDTV_CODE
   (logged as a sim event, since there is no TV screen to read it from). */
const SIM_ANDROIDTV_CODE = "A1B2C3";
const SIM_ANDROIDTV_FOUND = [{ name: "Living Room TV", host: "192.168.0.60" }];
const SIM_ANDROIDTV_COMMANDS = [
  "PowerOn", "PowerOff", "PowerToggle", "DirectionUp", "DirectionDown", "DirectionLeft",
  "DirectionRight", "Select", "Back", "Home", "Menu", "Settings", "Info", "Guide",
  "VolumeUp", "VolumeDown", "Mute", "ChannelUp", "ChannelDown", "PrevChannel", "Play",
  "Pause", "PlayPause", "Stop", "FastForward", "Rewind", "SkipForward", "SkipBack",
  "Record", "Captions", "Search", "Assistant", "InputHdmi1", "InputHdmi2", "InputHdmi3",
  "InputHdmi4", "InputNext", "Red", "Green", "Yellow", "Blue", "Number0", "Number1",
  "Number2", "Number3", "Number4", "Number5", "Number6", "Number7", "Number8", "Number9"
];
const simAndroidTv = {
  tvs: new Map(),
  profiles: new Map(), // tv id -> inputs-<id>.tsv text (codex_androidtv's input profile)
  pair: { state: "idle", host: "", name: "", error: "", tvId: "", at: 0 }
};
const SIM_ANDROIDTV_PRESETS = path.join(SIM_DIR, "..", "..", "payload", "androidtv", "input-presets.json");

// A network TV's inputs as the writer keeps them (codexactivity
// androidTvResolveInputs): the request's, else the device's current ones, else
// HDMI 1-4; Input<n> commands follow the inputs.
function simAndroidTvInputs(entry, d) {
  let list = null;
  if (d.inputs !== undefined && d.inputs !== null) {
    if (!Array.isArray(d.inputs) || d.inputs.length > MAX_SLOTS) return { error: `${d.name}: inputs must list at most ${MAX_SLOTS} inputs` };
    const names = new Set();
    const slots = new Set();
    list = [];
    for (const input of d.inputs) {
      const name = String(input?.name ?? "").trim();
      const slot = slotOf(input?.command);
      if (!name || name.length > 64 || /["\\]/.test(name)) return { error: `${d.name}: input names must be 1-64 characters without quotes or backslashes` };
      if (names.has(name.toLowerCase())) return { error: `${d.name}: input ${name} is listed twice` };
      if (!slot) return { error: `${d.name}: input ${name} needs an input slot command (InputHdmi1-4, Input5-Input${MAX_SLOTS})` };
      if (slots.has(slot)) return { error: `${d.name}: two inputs use ${slotCommand(slot)}` };
      names.add(name.toLowerCase());
      slots.add(slot);
      list.push({ name, command: slotCommand(slot) });
    }
  }
  const features = Array.isArray(entry.DeviceFeatures) ? entry.DeviceFeatures : [];
  const feature = features.find((f) => f?.__type === "InputFeature");
  if (!list) {
    list = feature
      ? [...(feature.Inputs ?? [])].sort((a, b) => (a.InputOrder ?? 0) - (b.InputOrder ?? 0))
        // As the Lua writer: current inputs are kept as they are, including
        // ones set up before slots with another command (Home, say).
        .map((i) => ({ name: i.InputName, command: i.Actions?.[0]?.IRCommandName })).filter((i) => i.command)
      : (entry.Commands?.length ? [] : [1, 2, 3, 4].map((n) => ({ name: `HDMI ${n}`, command: slotCommand(n) })));
  }
  const delay = Number.isInteger(d.inputDelay) ? d.inputDelay : feature?.InputDelay ?? 0;
  return { list, delay };
}

function simApplyAndroidTvInputs(entry, list, delay) {
  const id = entry.Device["Id-"];
  const base = entry.Commands.filter((c) => SIM_ANDROIDTV_COMMANDS.includes(c.Name));
  const extra = list.filter((i) => !SIM_ANDROIDTV_COMMANDS.includes(i.command)).map((i) => {
    const before = entry.Commands.find((c) => c.Name === i.command);
    return before ?? { Name: i.command, "Id-": id * 100 + 60 + slotOf(i.command), TransportType: 64, KeyCode: "", Raw: null,
      Parameters: [{ Key: "{c}", Value: i.command }], IsLearned: false };
  });
  entry.Commands = [...base, ...extra];
  entry.DeviceFeatures = (entry.DeviceFeatures ?? []).filter((f) => f?.__type !== "InputFeature");
  if (list.length) {
    entry.DeviceFeatures.unshift({
      __type: "InputFeature", "DeviceId-": id, Id: 0, State: 1, InputType: 1, InputDelay: delay, DefaultInputDelay: delay,
      Inputs: list.map((i, n) => ({ InputName: i.name, InputOrder: n + 1, IsActiveInput: true, ActionSetTypeId: 1,
        Actions: [{ __type: "IRPressAction", IRCommandName: i.command, Order: 0, Duration: null, ActionId: 0 }] })),
      NextActions: [], PreviousActions: []
    });
  }
}

function simAndroidTvPairState() {
  const p = simAndroidTv.pair;
  const age = Date.now() - p.at;
  if (p.state === "preparing" && age > 1200) { p.state = "connecting"; p.at = Date.now(); }
  if (p.state === "connecting" && age > 600) {
    p.state = "code";
    logEvent({ type: "androidtv-pair-code", host: p.host, code: SIM_ANDROIDTV_CODE });
  }
  if (p.state === "checking" && age > 500) {
    p.state = "paired";
    p.tvId = "androidtv" + Buffer.from(p.host).toString("hex").slice(-8).padStart(8, "0");
    // SIM_ANDROIDTV_ASLEEP=1: the TV is in deep standby (off the network) and
    // hasn't told the hub its brand yet, until "Turn on the TV" wakes it.
    simAndroidTv.tvs.set(p.tvId, { id: p.tvId, name: p.name || "Android TV", host: p.host, on: false, asleep: process.env.SIM_ANDROIDTV_ASLEEP === "1" });
  }
  return { ok: true, state: p.state, host: p.host, name: p.name, error: p.error, tvId: p.tvId };
}

function simAndroidTvTag(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-androidtv-");
}

function simAndroidTvTokenOf(entry) {
  return (entry?.Device?.Tokens?.Parameters ?? []).find((t) => t?.Key === "{d}")?.Value ?? "";
}

function handleAndroidTvDevices(res, params) {
  const devices = Array.isArray(params.devices) ? params.devices : null;
  if (!devices) {
    sendError(res, 400, "body must be one JSON object with a devices list");
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(simAndroidTvTag).map((e) => [simAndroidTvTokenOf(e), e]));
  const others = entries.filter((e) => !simAndroidTvTag(e));
  for (const d of devices) {
    if (!/^androidtv[0-9a-f]+$/.test(String(d.entity ?? ""))) {
      sendJson(res, 422, { ok: false, error: `device needs a paired TV id such as androidtv1a2b3c4d` });
      return;
    }
    if (others.some((e) => String(e.Device?.Name ?? "").toLowerCase() === String(d.name ?? "").toLowerCase())) {
      sendJson(res, 422, { ok: false, error: `another device is already named ${d.name}` });
      return;
    }
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of devices) {
    const existing = owned.get(d.entity);
    if (existing) {
      const inputs = simAndroidTvInputs(existing, d);
      if (inputs.error) {
        sendJson(res, 422, { ok: false, localOnly: true, error: inputs.error });
        return;
      }
      const deviceId = String(existing.Device["Id-"]);
      const keptNames = new Set(inputs.list.map((i) => i.name));
      for (const activity of state.activityList?.Activities ?? []) {
        for (const role of activity.Roles ?? []) {
          const selected = role?.SelectedInput?.Name;
          if (String(role?.["DeviceId-"]) === deviceId && typeof selected === "string" && !keptNames.has(selected)) {
            sendJson(res, 422, { ok: false, localOnly: true,
              error: `${d.name}: activities still use inputs this change removes: "${activity.Name}" switches it to ${selected}` });
            return;
          }
        }
      }
    }
  }
  for (const d of devices) {
    let entry = owned.get(d.entity);
    if (!entry) {
      // Count the TVs this request already added, so two new TVs never share an id.
      const id = nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
      entry = {
        Device: {
          "Id-": id, Name: d.name, Manufacturer: d.manufacturer || "Android TV", Model: d.model || "Android TV",
          DeviceTypeDisplayName: "Television", DeviceType: 1, Transport: 64, Icon: 1,
          Tokens: { Parameters: [{ Key: "{d}", Value: d.entity }] },
          AutoDetectedDevice: { Id: `melodious-androidtv-${id}` }
        },
        Commands: SIM_ANDROIDTV_COMMANDS.map((name, i) => ({
          Name: name, "Id-": id * 100 + i, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: name }], IsLearned: false
        })),
        DeviceFeatures: []
      };
      result.added.push(d.name);
      const inputs = simAndroidTvInputs({ ...entry, Commands: [] }, d);
      simApplyAndroidTvInputs(entry, inputs.error ? [] : inputs.list, inputs.delay ?? 0);
    } else {
      entry.Device.Name = d.name;
      const inputs = simAndroidTvInputs(entry, d);
      simApplyAndroidTvInputs(entry, inputs.list, inputs.delay);
      result.updated.push(d.name);
    }
    kept.push(entry);
    result.devices.push({ entity: d.entity, deviceId: String(entry.Device["Id-"]), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!devices.some((d) => d.entity === token)) result.removed.push(entry.Device.Name);
  }
  state.deviceList.DevicesWithFeatures = kept;
  state.revision = newRevision();
  result.changed = true;
  logEvent({ type: "androidtv-devices", ...result });
  sendJson(res, 200, result);
}

/* Amazon Fire TVs (com.melodious.firetv). Pairing walks preparing → connecting
   → checking (the sim accepts the TV's ADB prompt by itself after a pause)
   → paired. */
const SIM_FIRETV_COMMANDS = [
  "PowerOn", "PowerOff", "PowerToggle", "DirectionUp", "DirectionDown", "DirectionLeft",
  "DirectionRight", "Select", "Back", "Home", "Menu", "Settings",
  "VolumeUp", "VolumeDown", "Mute", "ChannelUp", "ChannelDown", "PlayPause", "Stop",
  "FastForward", "Rewind", "SkipForward", "SkipBack", "Search", "PairRemote",
  "InputMenu", "InputHdmi1", "InputHdmi2", "InputHdmi3", "InputHdmi4"
];
const simFireTv = {
  tvs: new Map(),
  pair: { state: "idle", host: "", name: "", error: "", tvId: "", at: 0 }
};

function simFireTvPairState() {
  const p = simFireTv.pair;
  const age = Date.now() - p.at;
  if (p.state === "preparing" && age > 800) { p.state = "connecting"; p.at = Date.now(); }
  else if (p.state === "connecting" && age > 600) { p.state = "checking"; p.at = Date.now(); }
  else if (p.state === "checking" && age > 1200) {
    p.state = "paired";
    p.tvId = "firetv" + Buffer.from(p.host).toString("hex").slice(-8).padStart(8, "0");
    simFireTv.tvs.set(p.tvId, { id: p.tvId, name: p.name || "Fire TV", host: p.host, on: true });
  }
  return { ok: true, state: p.state, host: p.host, name: p.name, error: p.error, tvId: p.tvId };
}

function simFireTvTag(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-firetv-");
}

function simFireTvTokenOf(entry) {
  return (entry?.Device?.Tokens?.Parameters ?? []).find((t) => t?.Key === "{d}")?.Value ?? "";
}

function handleFireTvDevices(res, params) {
  const devices = Array.isArray(params.devices) ? params.devices : null;
  if (!devices) {
    sendError(res, 400, "body must be one JSON object with a devices list");
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(simFireTvTag).map((e) => [simFireTvTokenOf(e), e]));
  const others = entries.filter((e) => !simFireTvTag(e));
  for (const d of devices) {
    if (!/^firetv[0-9a-f]+$/.test(String(d.entity ?? ""))) {
      sendJson(res, 422, { ok: false, error: `device needs a paired Fire TV id such as firetv1a2b3c4d` });
      return;
    }
    if (others.some((e) => String(e.Device?.Name ?? "").toLowerCase() === String(d.name ?? "").toLowerCase())) {
      sendJson(res, 422, { ok: false, error: `another device is already named ${d.name}` });
      return;
    }
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of devices) {
    let entry = owned.get(d.entity);
    if (!entry) {
      const id = nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
      entry = {
        Device: {
          "Id-": id, Name: d.name, Manufacturer: "Amazon", Model: "Fire TV",
          DeviceTypeDisplayName: "Television", DeviceType: 1, Transport: 64, Icon: 1,
          Tokens: { Parameters: [{ Key: "{d}", Value: d.entity }] },
          AutoDetectedDevice: { Id: `melodious-firetv-${id}` }
        },
        Commands: SIM_FIRETV_COMMANDS.map((name, i) => ({
          Name: name, "Id-": id * 100 + i, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: name }], IsLearned: false
        })),
        DeviceFeatures: [{
          __type: "InputFeature", "DeviceId-": id, Id: 0, State: 1, InputType: 1, InputDelay: 0, DefaultInputDelay: 0,
          Inputs: [1, 2, 3, 4].map((n) => ({ InputName: `HDMI ${n}`, InputOrder: n, IsActiveInput: true, ActionSetTypeId: 1,
            Actions: [{ __type: "IRPressAction", IRCommandName: `InputHdmi${n}`, Order: 0, Duration: null, ActionId: 0 }] })),
          NextActions: [], PreviousActions: []
        }]
      };
      result.added.push(d.name);
    } else {
      entry.Device.Name = d.name;
      result.updated.push(d.name);
    }
    kept.push(entry);
    result.devices.push({ entity: d.entity, deviceId: String(entry.Device["Id-"]), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!devices.some((d) => d.entity === token)) result.removed.push(entry.Device.Name);
  }
  state.deviceList.DevicesWithFeatures = kept;
  state.revision = newRevision();
  result.changed = true;
  logEvent({ type: "firetv-devices", ...result });
  sendJson(res, 200, result);
}

/* Sonos speakers (com.melodious.sonos). Pairing walks connecting → paired;
   the sim speaker always answers with the same two Favourites. */
const SIM_SONOS_COMMANDS = [
  "Play", "Pause", "Stop", "Next", "Previous",
  "VolumeUp", "VolumeDown", "Mute", "InputLineIn", "InputTv"
];
const SIM_SONOS_FAVOURITES = [
  { id: "1", title: "BBC Radio 2", command: "Favourite BBC Radio 2" },
  { id: "2", title: "Morning Playlist", command: "Favourite Morning Playlist" }
];
const simSonos = {
  speakers: new Map(),
  pair: { state: "idle", host: "", name: "", error: "", tvId: "", at: 0 }
};

function simSonosPairState() {
  const p = simSonos.pair;
  const age = Date.now() - p.at;
  if (p.state === "connecting" && age > 900) {
    p.state = "paired";
    p.tvId = "sonos" + Buffer.from(p.host).toString("hex").slice(-8).padStart(8, "0");
    if (!simSonos.speakers.has(p.tvId)) {
      simSonos.speakers.set(p.tvId, { id: p.tvId, name: p.name || "Sonos speaker", host: p.host });
    }
  }
  return { ok: true, state: p.state, host: p.host, name: p.name, error: p.error, tvId: p.tvId };
}

function simSonosPublicSpeaker(sp) {
  return {
    id: sp.id, name: sp.name, host: sp.host, mac: "", uid: "RINCON_000E5873A1B21400",
    serial: "", paired: true, connected: true, reachable: true,
    power: "standby", transport: "STOPPED", input: "none", track: "",
    volume: 25, muted: false, favCount: SIM_SONOS_FAVOURITES.length, keysSent: 0,
    hasLineIn: false, hasTv: false, grouped: false,
    vendor: "Sonos, Inc.", model: "Sonos Era 100", error: "",
    favourites: SIM_SONOS_FAVOURITES
  };
}

function simSonosTag(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-sonos-");
}

function simSonosTokenOf(entry) {
  return (entry?.Device?.Tokens?.Parameters ?? []).find((t) => t?.Key === "{d}")?.Value ?? "";
}

function simSonosCommands(id, favourites) {
  const fixed = SIM_SONOS_COMMANDS.map((name, i) => ({
    Name: name, "Id-": id * 100 + i, TransportType: 64, KeyCode: "", Raw: null,
    Parameters: [{ Key: "{c}", Value: name }], IsLearned: false
  }));
  const favs = (Array.isArray(favourites) ? favourites : []).map((f, i) => ({
    Name: String(f.name), "Id-": id * 100 + 50 + i, TransportType: 64, KeyCode: "", Raw: null,
    Parameters: [{ Key: "{c}", Value: `fav:${f.id}` }], IsLearned: false
  }));
  return [...fixed, ...favs];
}

function handleSonosDevices(res, params) {
  const devices = Array.isArray(params.devices) ? params.devices : null;
  if (!devices) {
    sendError(res, 400, "body must be one JSON object with a devices list");
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(simSonosTag).map((e) => [simSonosTokenOf(e), e]));
  const others = entries.filter((e) => !simSonosTag(e));
  for (const d of devices) {
    if (!/^sonos[0-9a-f]+$/.test(String(d.entity ?? ""))) {
      sendJson(res, 422, { ok: false, error: `device needs a paired speaker id such as sonos1a2b3c4d` });
      return;
    }
    if (others.some((e) => String(e.Device?.Name ?? "").toLowerCase() === String(d.name ?? "").toLowerCase())) {
      sendJson(res, 422, { ok: false, error: `another device is already named ${d.name}` });
      return;
    }
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of devices) {
    let entry = owned.get(d.entity);
    if (!entry) {
      const id = nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
      entry = {
        Device: {
          "Id-": id, Name: d.name, Manufacturer: "Sonos", Model: "Sonos speaker",
          DeviceTypeDisplayName: "Speaker", DeviceType: 44, Transport: 64, Icon: 44,
          Tokens: { Parameters: [{ Key: "{d}", Value: d.entity }] },
          AutoDetectedDevice: { Id: `melodious-sonos-${id}` }
        },
        Commands: simSonosCommands(id, d.favourites),
        DeviceFeatures: [{
          __type: "InputFeature", "DeviceId-": id, Id: 0, State: 1, InputType: 1, InputDelay: 0, DefaultInputDelay: 0,
          Inputs: [
            { name: "Line-In", command: "InputLineIn" },
            { name: "TV", command: "InputTv" }
          ].map((inp, i) => ({ InputName: inp.name, InputOrder: i + 1, IsActiveInput: true, ActionSetTypeId: 1,
            Actions: [{ __type: "IRPressAction", IRCommandName: inp.command, Order: 0, Duration: null, ActionId: 0 }] })),
          NextActions: [], PreviousActions: []
        }]
      };
      result.added.push(d.name);
    } else {
      entry.Device.Name = d.name;
      if (Array.isArray(d.favourites)) entry.Commands = simSonosCommands(entry.Device["Id-"], d.favourites);
      result.updated.push(d.name);
    }
    const features = Array.isArray(entry.DeviceFeatures) ? entry.DeviceFeatures : [];
    entry.DeviceFeatures = features;
    let power = features.find((f) => String(f?.__type ?? "").includes("PowerFeature"));
    if (!power) {
      power = {
        __type: "PowerFeature", "DeviceId-": entry.Device["Id-"], Id: 0, State: 1,
        PowerOnDelay: 0, DefaultPowerOnDelay: 0,
        IsPowerAlwaysOn: false, IsPoweredOnBetweenActivities: false,
      };
      features.unshift(power);
    }
    power.PowerTypeId = 0;
    power.PowerOnActions = [];
    power.PowerOffActions = [];
    power.PowerToggleActions = [];
    kept.push(entry);
    result.devices.push({ entity: d.entity, deviceId: String(entry.Device["Id-"]), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!devices.some((d) => d.entity === token)) result.removed.push(entry.Device.Name);
  }
  state.deviceList.DevicesWithFeatures = kept;
  state.revision = newRevision();
  result.changed = true;
  logEvent({ type: "sonos-devices", ...result });
  sendJson(res, 200, result);
}

/* Enigma2 receivers (com.melodious.enigma2). Pairing is a connection test:
   connecting → checking → paired (the sim's receiver answers by itself). */
const SIM_ENIGMA2_COMMANDS = [
  "PowerOn", "PowerOff", "PowerToggle", "Mute", "VolumeUp", "VolumeDown",
  "DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select",
  "Menu", "Exit", "Back", "Home", "Red", "Green", "Yellow", "Blue",
  "ChannelUp", "ChannelDown", "Play", "Pause", "Stop", "Record", "Rewind",
  "FastForward", "Previous", "Next", "SkipBack", "SkipForward", "Info", "Guide",
  "PVR", "Timer", "Subtitle", "Audio", "Teletext", "Aspect", "TV", "Radio",
  "List", "Favorites", "PiP", "Help", "Settings", "Portal", "Sleep", "Options",
  "ContextMenu", "F1", "F2", "VOD", "Enter",
  "Number0", "Number1", "Number2", "Number3", "Number4",
  "Number5", "Number6", "Number7", "Number8", "Number9"
];
const simEnigma2 = {
  tvs: new Map(),
  pair: { state: "idle", host: "", name: "", error: "", boxId: "", at: 0 }
};

function simEnigma2PairState() {
  const p = simEnigma2.pair;
  const age = Date.now() - p.at;
  if (p.state === "connecting" && age > 500) { p.state = "checking"; p.at = Date.now(); }
  else if (p.state === "checking" && age > 900) {
    p.state = "paired";
    p.boxId = "enigma2" + Buffer.from(`${p.host}:${p.port}`).toString("hex").slice(-8).padStart(8, "0");
    simEnigma2.tvs.set(p.boxId, { id: p.boxId, name: p.name || "Enigma2 receiver", host: p.host,
                                  port: p.port, https: Boolean(p.https), on: true });
  }
  return { ok: true, state: p.state, host: p.host, name: p.name, error: p.error, boxId: p.boxId };
}

function simEnigma2Tag(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-enigma2-");
}

function simEnigma2TokenOf(entry) {
  return (entry?.Device?.Tokens?.Parameters ?? []).find((t) => t?.Key === "{d}")?.Value ?? "";
}

function handleEnigma2Devices(res, params) {
  const devices = Array.isArray(params.devices) ? params.devices : null;
  if (!devices) {
    sendError(res, 400, "body must be one JSON object with a devices list");
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(simEnigma2Tag).map((e) => [simEnigma2TokenOf(e), e]));
  const others = entries.filter((e) => !simEnigma2Tag(e));
  for (const d of devices) {
    if (!/^enigma2[0-9a-f]+$/.test(String(d.entity ?? ""))) {
      sendJson(res, 422, { ok: false, error: `device needs a paired Enigma2 receiver id such as enigma21a2b3c4d` });
      return;
    }
    if (others.some((e) => String(e.Device?.Name ?? "").toLowerCase() === String(d.name ?? "").toLowerCase())) {
      sendJson(res, 422, { ok: false, error: `another device is already named ${d.name}` });
      return;
    }
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of devices) {
    let entry = owned.get(d.entity);
    if (!entry) {
      const id = nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
      entry = {
        Device: {
          "Id-": id, Name: d.name, Manufacturer: "Enigma2", Model: "Enigma2 receiver",
          DeviceTypeDisplayName: "Television", DeviceType: 1, Transport: 64, Icon: 1,
          Tokens: { Parameters: [{ Key: "{d}", Value: d.entity }] },
          AutoDetectedDevice: { Id: `melodious-enigma2-${id}` }
        },
        Commands: SIM_ENIGMA2_COMMANDS.map((name, i) => ({
          Name: name, "Id-": id * 100 + i, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: name }], IsLearned: false
        })),
        DeviceFeatures: []
      };
      result.added.push(d.name);
    } else {
      entry.Device.Name = d.name;
      result.updated.push(d.name);
    }
    kept.push(entry);
    result.devices.push({ entity: d.entity, deviceId: String(entry.Device["Id-"]), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!devices.some((d) => d.entity === token)) result.removed.push(entry.Device.Name);
  }
  state.deviceList.DevicesWithFeatures = kept;
  state.revision = newRevision();
  result.changed = true;
  logEvent({ type: "enigma2-devices", ...result });
  sendJson(res, 200, result);
}


/* Denon / Marantz receivers and HEOS players (com.melodious.denon).
   Pairing settles to paired after a pause; the canned receiver reports
   renamed inputs and the canned player two favourites. */
const SIM_DENON_AVR_COMMANDS = [
  "PowerOn", "PowerOff", "VolumeUp", "VolumeDown", "MuteOn", "MuteOff", "Mute",
  "InputHdmi1", "InputHdmi2", "InputHdmi3", "InputHdmi4", "InputHdmi5", "InputHdmi6",
  "InputHdmi7", "InputSatCbl", "InputDvd", "InputBd", "InputGame", "InputMplay",
  "InputTv", "InputTuner", "InputNet", "InputUsb", "InputBt", "InputCd",
  "InputAux1", "InputPhono",
  "SoundModeDirect", "SoundModePure", "SoundModeStereo", "SoundModeMovie",
  "SoundModeMusic", "SoundModeGame",
  "Zone2PowerOn", "Zone2PowerOff", "Zone2VolumeUp", "Zone2VolumeDown", "Zone2Mute",
  "Zone3PowerOn", "Zone3PowerOff", "Zone3VolumeUp", "Zone3VolumeDown", "Zone3Mute"
];
const SIM_DENON_HEOS_COMMANDS = [
  "Play", "Pause", "PlayPause", "Stop", "Next", "Previous",
  "VolumeUp", "VolumeDown", "MuteOn", "MuteOff", "Mute",
  "Preset1", "Preset2", "Preset3", "Preset4", "Preset5", "Preset6"
];
const SIM_DENON_INPUT_COMMANDS = {
  HDMI1: "InputHdmi1", HDMI2: "InputHdmi2", HDMI3: "InputHdmi3", HDMI4: "InputHdmi4",
  HDMI5: "InputHdmi5", HDMI6: "InputHdmi6", HDMI7: "InputHdmi7",
  "SAT/CBL": "InputSatCbl", DVD: "InputDvd", BD: "InputBd", GAME: "InputGame",
  MPLAY: "InputMplay", TV: "InputTv", TUNER: "InputTuner", NET: "InputNet",
  "USB/IPOD": "InputUsb", BT: "InputBt", CD: "InputCd", AUX1: "InputAux1", PHONO: "InputPhono"
};
const simDenon = {
  devices: new Map(),
  pair: { state: "idle", host: "", name: "", typeId: "avr", pid: "", error: "", deviceId: "", at: 0 }
};

const SIM_DENON_FAMILIES = {
  avr: {
    tag: "melodious-denonavr-", idRe: /^denonavr[0-9a-f]+$/, idHint: "denonavr1a2b3c4d",
    commands: SIM_DENON_AVR_COMMANDS, manufacturer: "Denon", model: "Denon receiver",
    inputs: [
      ["HDMI 1", "InputHdmi1"], ["HDMI 2", "InputHdmi2"], ["HDMI 3", "InputHdmi3"],
      ["HDMI 4", "InputHdmi4"], ["SAT/CBL", "InputSatCbl"], ["Blu-ray", "InputBd"],
      ["TV", "InputTv"], ["Tuner", "InputTuner"], ["Network", "InputNet"]
    ]
  },
  heos: {
    tag: "melodious-heos-", idRe: /^heos[0-9a-f]+$/, idHint: "heos1a2b3c4d",
    commands: SIM_DENON_HEOS_COMMANDS, manufacturer: "HEOS", model: "HEOS player",
    inputs: [["Preset 1", "Preset1"], ["Preset 2", "Preset2"], ["Preset 3", "Preset3"]]
  }
};

function simDenonPairState() {
  const p = simDenon.pair;
  const age = Date.now() - p.at;
  if (p.state === "preparing" && age > 700) {
    const prefix = p.typeId === "heos" ? "heos" : "denonavr";
    p.deviceId = prefix + Buffer.from(p.host + p.typeId).toString("hex").slice(-8).padStart(8, "0");
    p.state = "paired";
    const dev = p.typeId === "heos"
      ? {
          id: p.deviceId, typeId: "heos", name: p.name || "Living Room", host: p.host, mac: "",
          connected: true, on: true, power: "on", paired: true, playstate: "stop",
          volume: 20, muted: false, vendor: "HEOS", model: "HEOS 7", pid: "123456789",
          favourites: [
            { name: "Radio Paradise", mid: "mid-radio-paradise" },
            { name: "Jazz FM", mid: "mid-jazz-fm" }
          ],
          error: ""
        }
      : {
          id: p.deviceId, typeId: "avr", name: p.name || "AVR-X3800H", host: p.host, mac: "00:11:22:33:44:55",
          connected: true, on: true, power: "on", paired: true, input: "Apple TV",
          input_code: "HDMI1", volume: 46, muted: false, soundmode: "DIRECT",
          vendor: "Denon", model: "AVR-X3800H",
          inputs: [
            { code: "HDMI1", name: "Apple TV" }, { code: "HDMI2", name: "HDMI 2" },
            { code: "SAT/CBL", name: "CBL/SAT" }, { code: "TV", name: "TV AUDIO" },
            { code: "TUNER", name: "Tuner" }, { code: "NET", name: "NETWORK" }
          ],
          error: ""
        };
    simDenon.devices.set(p.deviceId, dev);
  }
  const dev = simDenon.devices.get(p.deviceId);
  return {
    ok: true, state: p.state, host: p.host, typeId: p.typeId,
    name: dev?.name ?? p.name, error: p.error, deviceId: p.deviceId,
    model: dev?.model ?? "", vendor: dev?.vendor ?? "",
    ...(dev?.pid ? { pid: dev.pid } : {}),
    ...(dev?.inputs ? { inputs: dev.inputs } : {}),
    ...(dev?.favourites ? { favourites: dev.favourites } : {})
  };
}

function handleDenonDevices(res, params, kind) {
  const fam = SIM_DENON_FAMILIES[kind];
  const devices = Array.isArray(params.devices) ? params.devices : null;
  if (!devices) {
    sendError(res, 400, "body must be one JSON object with a devices list");
    return;
  }
  const isFam = (entry) => String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(fam.tag);
  const tokenOf = (entry) => (entry?.Device?.Tokens?.Parameters ?? []).find((t) => t?.Key === "{d}")?.Value ?? "";
  const entries = deviceEntries();
  const owned = new Map(entries.filter(isFam).map((e) => [tokenOf(e), e]));
  const others = entries.filter((e) => !isFam(e));
  for (const d of devices) {
    if (!fam.idRe.test(String(d.entity ?? ""))) {
      sendJson(res, 422, { ok: false, error: `device needs an id such as ${fam.idHint}` });
      return;
    }
    if (others.some((e) => String(e.Device?.Name ?? "").toLowerCase() === String(d.name ?? "").toLowerCase())) {
      sendJson(res, 422, { ok: false, error: `another device is already named ${d.name}` });
      return;
    }
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of devices) {
    let entry = owned.get(d.entity);
    if (!entry) {
      const id = nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
      const renamed = new Map();
      if (kind === "avr" && Array.isArray(d.inputs)) {
        for (const input of d.inputs) {
          const fixed = SIM_DENON_INPUT_COMMANDS[String(input.code ?? "").toUpperCase()];
          if (fixed) renamed.set(fixed, { label: `Input ${input.name}`, inputName: String(input.name) });
        }
      }
      const commands = fam.commands.map((name, i) => {
        const rename = renamed.get(name);
        return {
          Name: rename ? rename.label : name, "Id-": id * 100 + i, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: rename ? name.toLowerCase() : name }], IsLearned: false
        };
      });
      if (kind === "heos" && Array.isArray(d.favourites)) {
        for (const fav of d.favourites) {
          commands.push({
            Name: String(fav.name), "Id-": id * 100 + commands.length, TransportType: 64, KeyCode: "", Raw: null,
            Parameters: [{ Key: "{c}", Value: String(fav.value ?? (fav.mid ? `fav:${fav.mid}` : "")) }], IsLearned: false
          });
        }
      }
      const inputList = kind === "avr" && Array.isArray(d.inputs) && d.inputs.length
        ? d.inputs.map((input, i) => {
            const fixed = SIM_DENON_INPUT_COMMANDS[String(input.code ?? "").toUpperCase()] ?? "";
            const label = renamed.get(fixed)?.label ?? String(input.name ?? fixed);
            return { InputName: String(input.name), InputOrder: i + 1, IsActiveInput: true, ActionSetTypeId: 1,
              Actions: [{ __type: "IRPressAction", IRCommandName: label, Order: 0, Duration: null, ActionId: 0 }] };
          })
        : fam.inputs.map(([name, command], i) => ({ InputName: name, InputOrder: i + 1, IsActiveInput: true, ActionSetTypeId: 1,
            Actions: [{ __type: "IRPressAction", IRCommandName: command, Order: 0, Duration: null, ActionId: 0 }] }));
      entry = {
        Device: {
          "Id-": id, Name: d.name, Manufacturer: d.manufacturer || fam.manufacturer, Model: d.model || fam.model,
          DeviceTypeDisplayName: "Home Appliance", DeviceType: 44, Transport: 64, Icon: 44,
          Tokens: { Parameters: [{ Key: "{d}", Value: d.entity }] },
          AutoDetectedDevice: { Id: `${fam.tag}${id}` }
        },
        Commands: commands,
        DeviceFeatures: [{
          __type: "InputFeature", "DeviceId-": id, Id: 0, State: 1, InputType: 1, InputDelay: 0, DefaultInputDelay: 0,
          Inputs: inputList,
          NextActions: [], PreviousActions: []
        }]
      };
      result.added.push(d.name);
    } else {
      entry.Device.Name = d.name;
      result.updated.push(d.name);
    }
    kept.push(entry);
    result.devices.push({ entity: d.entity, deviceId: String(entry.Device["Id-"]), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!devices.some((d) => d.entity === token)) result.removed.push(entry.Device.Name);
  }
  state.deviceList.DevicesWithFeatures = kept;
  state.revision = newRevision();
  result.changed = true;
  logEvent({ type: kind === "heos" ? "heos-devices" : "denon-devices", ...result });
  sendJson(res, 200, result);
}


/* Xbox consoles (com.melodious.xbox). Pairing walks connecting → paired; the
   sim's console answers the hub's probe by itself after a pause. */
const SIM_XBOX_COMMANDS = ["PowerOn"];
const simXbox = {
  consoles: new Map(),
  pair: { state: "idle", host: "", name: "", error: "", consoleId: "", at: 0 }
};

function simXboxPairState() {
  const p = simXbox.pair;
  const age = Date.now() - p.at;
  if (p.state === "connecting" && age > 900) {
    p.state = "paired";
    p.consoleId = "xbox" + Buffer.from(p.host).toString("hex").slice(-8).padStart(8, "0");
    simXbox.consoles.set(p.consoleId, { id: p.consoleId, name: p.name || "Xbox", host: p.host, on: true });
  }
  return { ok: true, state: p.state, host: p.host, name: p.name, error: p.error, consoleId: p.consoleId };
}

function simXboxTag(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-xbox-");
}

function simXboxTokenOf(entry) {
  return (entry?.Device?.Tokens?.Parameters ?? []).find((t) => t?.Key === "{d}")?.Value ?? "";
}

function handleXboxDevices(res, params) {
  const devices = Array.isArray(params.devices) ? params.devices : null;
  if (!devices) {
    sendError(res, 400, "body must be one JSON object with a devices list");
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(simXboxTag).map((e) => [simXboxTokenOf(e), e]));
  const others = entries.filter((e) => !simXboxTag(e));
  for (const d of devices) {
    if (!/^xbox[0-9a-f]+$/.test(String(d.entity ?? ""))) {
      sendJson(res, 422, { ok: false, error: `device needs a paired Xbox id such as xbox1a2b3c4d` });
      return;
    }
    if (others.some((e) => String(e.Device?.Name ?? "").toLowerCase() === String(d.name ?? "").toLowerCase())) {
      sendJson(res, 422, { ok: false, error: `another device is already named ${d.name}` });
      return;
    }
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of devices) {
    let entry = owned.get(d.entity);
    if (!entry) {
      const id = nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
      entry = {
        Device: {
          "Id-": id, Name: d.name, Manufacturer: "Microsoft", Model: "Xbox",
          DeviceTypeDisplayName: "Game Console", DeviceType: 23, Transport: 64, Icon: 23,
          Tokens: { Parameters: [{ Key: "{d}", Value: d.entity }] },
          AutoDetectedDevice: { Id: `melodious-xbox-${id}` }
        },
        Commands: SIM_XBOX_COMMANDS.map((name, i) => ({
          Name: name, "Id-": id * 100 + i, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: name }], IsLearned: false
        })),
        DeviceFeatures: []
      };
      result.added.push(d.name);
    } else {
      entry.Device.Name = d.name;
      result.updated.push(d.name);
    }
    kept.push(entry);
    result.devices.push({ entity: d.entity, deviceId: String(entry.Device["Id-"]), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!devices.some((d) => d.entity === token)) result.removed.push(entry.Device.Name);
  }
  state.deviceList.DevicesWithFeatures = kept;
  state.revision = newRevision();
  result.changed = true;
  logEvent({ type: "xbox-devices", ...result });
  sendJson(res, 200, result);
}



/* Sony Bravia TVs (com.melodious.sony). Pairing walks connecting → paired
   (the sim accepts the pre-shared key by itself after a short pause). */
const SIM_SONY_COMMANDS = [
  "PowerOn", "PowerOff", "PowerToggle", "VolumeUp", "VolumeDown", "Mute",
  "DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select",
  "Back", "Home", "Exit", "Menu", "Display", "Guide", "Source",
  "Number0", "Number1", "Number2", "Number3", "Number4", "Number5", "Number6",
  "Number7", "Number8", "Number9", "Enter", "ChannelUp", "ChannelDown",
  "PreviousChannel", "Play", "Pause", "Stop", "FastForward", "Rewind",
  "Next", "Previous", "Record", "Red", "Green", "Yellow", "Blue",
  "Subtitles", "ClosedCaptions", "AudioTrack", "Dot", "Help", "Netflix",
  "YouTube", "PictureOff", "Wide", "TenKey", "Apps", "TopMenu",
  "SleepTimer", "Assistant", "InputHdmi1", "InputHdmi2", "InputHdmi3",
  "InputHdmi4", "InputTuner"
];
const SIM_SONY_INPUTS = [
  { slot: "tuner", uri: "extInput:dvbt", title: "TV" },
  { slot: "hdmi1", uri: "extInput:hdmi?port=1", title: "HDMI1" },
  { slot: "hdmi2", uri: "extInput:hdmi?port=2", title: "HDMI2" },
  { slot: "hdmi3", uri: "extInput:hdmi?port=3", title: "HDMI3" },
  { slot: "hdmi4", uri: "extInput:hdmi?port=4", title: "HDMI4" },
];
const simSony = {
  tvs: new Map(),
  pair: { state: "idle", host: "", name: "", mac: "", error: "", tvId: "", at: 0 }
};

function simSonyTvRecord(p) {
  return {
    id: p.tvId, name: p.name || "Sony Bravia TV", host: p.host,
    mac: p.mac || "AA:BB:CC:11:22:33", serial: "8071234", model: "KD-55XH9005",
    paired: true, connected: true, reachable: true, power: "on",
    input: "HDMI1", volume: 25, muted: false, keysSent: 0,
    vendor: "Sony", error: "", inputCount: SIM_SONY_INPUTS.length,
    inputs: SIM_SONY_INPUTS,
  };
}

function simSonyPairState() {
  const p = simSony.pair;
  const age = Date.now() - p.at;
  if (p.state === "connecting" && age > 900) {
    p.state = "paired";
    p.tvId = "sony" + Buffer.from(p.host).toString("hex").slice(-8).padStart(8, "0");
    simSony.tvs.set(p.tvId, simSonyTvRecord(p));
  }
  return { ok: true, state: p.state, host: p.host, name: p.name, error: p.error, tvId: p.tvId };
}

function simSonyTag(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-sony-");
}

function simSonyTokenOf(entry) {
  return (entry?.Device?.Tokens?.Parameters ?? []).find((t) => t?.Key === "{d}")?.Value ?? "";
}

function handleSonyDevices(res, params) {
  const devices = Array.isArray(params.devices) ? params.devices : null;
  if (!devices) {
    sendError(res, 400, "body must be one JSON object with a devices list");
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(simSonyTag).map((e) => [simSonyTokenOf(e), e]));
  const others = entries.filter((e) => !simSonyTag(e));
  for (const d of devices) {
    if (!/^sony[0-9a-f]+$/.test(String(d.entity ?? ""))) {
      sendJson(res, 422, { ok: false, error: `device needs a paired Sony TV id such as sony1a2b3c4d` });
      return;
    }
    if (others.some((e) => String(e.Device?.Name ?? "").toLowerCase() === String(d.name ?? "").toLowerCase())) {
      sendJson(res, 422, { ok: false, error: `another device is already named ${d.name}` });
      return;
    }
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  const simInputs = [
    { name: "TV (tuner)", command: "InputTuner" },
    ...[1, 2, 3, 4].map((n) => ({ name: `HDMI ${n}`, command: `InputHdmi${n}` })),
  ];
  for (const d of devices) {
    let entry = owned.get(d.entity);
    if (!entry) {
      const id = nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
      entry = {
        Device: {
          "Id-": id, Name: d.name, Manufacturer: "Sony", Model: "Sony Bravia TV",
          DeviceTypeDisplayName: "Television", DeviceType: 1, Transport: 64, Icon: 1,
          Tokens: { Parameters: [{ Key: "{d}", Value: d.entity }] },
          AutoDetectedDevice: { Id: `melodious-sony-${id}` }
        },
        Commands: SIM_SONY_COMMANDS.map((name, i) => ({
          Name: name, "Id-": id * 100 + i, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: name }], IsLearned: false
        })),
        DeviceFeatures: [{
          __type: "InputFeature", "DeviceId-": id, Id: 0, State: 1, InputType: 1, InputDelay: 0, DefaultInputDelay: 0,
          Inputs: simInputs.map((input, i) => ({
            InputName: input.name, InputOrder: i + 1, IsActiveInput: i === 0, ActionSetTypeId: 1,
            Actions: [{ __type: "IRPressAction", IRCommandName: input.command, Order: 0, Duration: null, ActionId: 0 }],
          })),
          NextActions: [], PreviousActions: []
        }]
      };
      result.added.push(d.name);
    } else {
      entry.Device.Name = d.name;
      result.updated.push(d.name);
    }
    kept.push(entry);
    result.devices.push({ entity: d.entity, deviceId: String(entry.Device["Id-"]), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!devices.some((d) => d.entity === token)) result.removed.push(entry.Device.Name);
  }
  state.deviceList.DevicesWithFeatures = kept;
  state.revision = newRevision();
  result.changed = true;
  logEvent({ type: "sony-devices", ...result });
  sendJson(res, 200, result);
}

function handleSwitch2Devices(res, params) {
  const devices = Array.isArray(params.devices) ? params.devices : null;
  if (!devices) {
    sendError(res, 400, "body must be one JSON object with a devices list");
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(isSwitch2Entry).map((e) => [switch2IdOf(e), e]));
  const others = entries.filter((e) => !isSwitch2Entry(e));
  const seenIds = new Set();
  const seenNames = new Set();
  const normalized = [];
  for (const d of devices) {
    const entity = String(d?.entity ?? "");
    if (!/^switch2[0-9a-f]+$/.test(entity)) {
      sendJson(res, 422, { ok: false, localOnly: true, error: "device needs a Switch 2 wake id such as switch21a2b3c4d" });
      return;
    }
    if (seenIds.has(entity)) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `${entity} is listed twice` });
      return;
    }
    seenIds.add(entity);
    const nameErr = switch2NameProblem(d?.name);
    if (nameErr) {
      sendJson(res, 422, { ok: false, localOnly: true, error: nameErr });
      return;
    }
    const name = String(d.name).trim();
    if (seenNames.has(name.toLowerCase())) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `two devices are named ${name}` });
      return;
    }
    if (others.some((e) => String(e.Device?.Name ?? "").toLowerCase() === name.toLowerCase())) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `another device is already named ${name}` });
      return;
    }
    seenNames.add(name.toLowerCase());
    const s2 = normalizeSwitch2Mac(d?.switch2Mac, "Switch 2 Bluetooth MAC");
    if (s2.error) {
      sendJson(res, 422, { ok: false, localOnly: true, error: s2.error });
      return;
    }
    const ctrl = normalizeSwitch2Mac(d?.controllerMac, "Bonded controller MAC");
    if (ctrl.error) {
      sendJson(res, 422, { ok: false, localOnly: true, error: ctrl.error });
      return;
    }
    if (s2.mac === ctrl.mac) {
      sendJson(res, 422, { ok: false, localOnly: true, error: "controllerMac must be a bonded controller's MAC, not the Switch 2's own MAC" });
      return;
    }
    const pid = normalizeSwitch2Pid(d?.pid);
    if (pid.error) {
      sendJson(res, 422, { ok: false, localOnly: true, error: pid.error });
      return;
    }
    normalized.push({ entity, name, switch2Mac: s2.mac, controllerMac: ctrl.mac, pid: pid.pid });
  }
  for (const [token, entry] of owned) {
    if (!seenIds.has(token)) {
      const devId = String(entry.Device["Id-"]);
      const usedInActivity = (state.activityList?.Activities ?? []).some((a) =>
        (a.Roles ?? []).some((r) => String(r?.["DeviceId-"]) === devId),
      );
      if (usedInActivity) {
        sendJson(res, 422, { ok: false, localOnly: true, error: `${entry.Device.Name} is still used by ActivityList; remove it from its activities and buttons first` });
        return;
      }
    }
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of normalized) {
    let entry = owned.get(d.entity);
    const tokens = {
      Parameters: [
        { Key: "{d}", Value: d.entity },
        { Key: "{s2mac}", Value: d.switch2Mac },
        { Key: "{cmac}", Value: d.controllerMac },
        { Key: "{pid}", Value: d.pid },
      ],
    };
    if (!entry) {
      const id = nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
      entry = {
        Device: {
          "Id-": id, Name: d.name, Manufacturer: "Nintendo", Model: "Switch 2",
          DeviceTypeDisplayName: "GameConsole", DeviceType: 23, Transport: 64, Icon: 23,
          Tokens: tokens,
          AutoDetectedDevice: { Id: `melodious-switch2-${id}` },
        },
        Commands: [{
          Name: "Wake", "Id-": id * 100 + 1, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: "Wake" }], IsLearned: false,
        }],
        DeviceFeatures: [{
          __type: "PowerFeature",
          "DeviceId-": id,
          Id: 0,
          State: 1,
          PowerTypeId: 1,
          PowerOnActions: [{ __type: "IRPressAction", IRCommandName: "Wake", Order: 0, Duration: null, ActionId: 0 }],
          PowerOffActions: [],
          PowerToggleActions: [],
          PowerOnDelay: 0,
          DefaultPowerOnDelay: 0,
          IsPowerAlwaysOn: false,
          IsPoweredOnBetweenActivities: false,
        }],
      };
      result.added.push(d.name);
    } else {
      entry.Device.Name = d.name;
      entry.Device.Tokens = tokens;
      result.updated.push(d.name);
    }
    kept.push(entry);
    result.devices.push({ entity: d.entity, deviceId: String(entry.Device["Id-"]), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!seenIds.has(token)) result.removed.push(entry.Device.Name);
  }
  if (!params.dryRun) {
    state.deviceList.DevicesWithFeatures = kept;
    state.revision = newRevision();
  }
  result.changed = result.added.length > 0 || result.updated.length > 0 || result.removed.length > 0;
  logEvent({ type: "switch2-devices", ...result });
  sendJson(res, 200, result);
}

function handleSwitch2Cmd(res, params) {
  const command = String(params.command ?? "");
  if (!/^(wake|poweron)$/i.test(command)) {
    sendJson(res, 400, { ok: false, error: "unsupported Switch 2 command; only Wake is supported" });
    return;
  }
  const s2 = normalizeSwitch2Mac(params.switch2Mac, "Switch 2 Bluetooth MAC");
  if (s2.error) {
    sendJson(res, 400, { ok: false, error: s2.error });
    return;
  }
  const ctrl = normalizeSwitch2Mac(params.controllerMac, "Bonded controller MAC");
  if (ctrl.error) {
    sendJson(res, 400, { ok: false, error: ctrl.error });
    return;
  }
  if (s2.mac === ctrl.mac) {
    sendJson(res, 400, { ok: false, error: "bonded controller MAC must differ from Switch 2 MAC" });
    return;
  }
  const pid = normalizeSwitch2Pid(params.pid);
  if (pid.error) {
    sendJson(res, 400, { ok: false, error: pid.error });
    return;
  }
  const payload = buildSwitch2WakePayload(s2.mac, pid.pid);
  const payloadHex = Buffer.from(payload).toString("hex").toUpperCase();
  const controllerMacReversedHex = Buffer.from([...ctrl.bytes].reverse()).toString("hex").toUpperCase();
  logEvent({
    type: "switch2-wake",
    source: "cmd",
    device: String(params.device ?? ""),
    command,
    switch2Mac: s2.mac,
    controllerMac: ctrl.mac,
    controllerMacReversedHex,
    pid: pid.pid,
    payloadHex,
  });
  sendJson(res, 200, { ok: true, payloadHex });
}

function handleWolDevices(res, params) {
  const devices = Array.isArray(params.devices) ? params.devices : null;
  if (!devices) {
    sendError(res, 400, "body must be one JSON object with a devices list");
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(isWolEntry).map((e) => [wolIdOf(e), e]));
  const others = entries.filter((e) => !isWolEntry(e));
  const seenIds = new Set();
  const seenNames = new Set();
  const normalized = [];
  for (const d of devices) {
    const entity = String(d?.entity ?? "");
    if (!/^wol[0-9a-f]+$/.test(entity)) {
      sendJson(res, 422, { ok: false, localOnly: true, error: "device needs a Wake-on-LAN id such as wol1a2b3c4d" });
      return;
    }
    if (seenIds.has(entity)) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `${entity} is listed twice` });
      return;
    }
    seenIds.add(entity);
    const nameErr = wolNameProblem(d?.name);
    if (nameErr) {
      sendJson(res, 422, { ok: false, localOnly: true, error: nameErr });
      return;
    }
    const name = String(d.name).trim();
    if (seenNames.has(name.toLowerCase())) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `two devices are named ${name}` });
      return;
    }
    if (others.some((e) => String(e.Device?.Name ?? "").toLowerCase() === name.toLowerCase())) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `another device is already named ${name}` });
      return;
    }
    seenNames.add(name.toLowerCase());
    const mac = normalizeSwitch2Mac(d?.mac, "MAC address");
    if (mac.error) {
      sendJson(res, 422, { ok: false, localOnly: true, error: mac.error });
      return;
    }
    normalized.push({ entity, name, mac: mac.mac });
  }
  for (const [token, entry] of owned) {
    if (!seenIds.has(token)) {
      const devId = String(entry.Device["Id-"]);
      const usedInActivity = (state.activityList?.Activities ?? []).some((a) =>
        (a.Roles ?? []).some((r) => String(r?.["DeviceId-"]) === devId),
      );
      if (usedInActivity) {
        sendJson(res, 422, { ok: false, localOnly: true, error: `${entry.Device.Name} is still used by ActivityList; remove it from its activities and buttons first` });
        return;
      }
    }
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of normalized) {
    let entry = owned.get(d.entity);
    const tokens = {
      Parameters: [
        { Key: "{d}", Value: d.entity },
        { Key: "{mac}", Value: d.mac },
      ],
    };
    if (!entry) {
      const id = nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
      entry = {
        Device: {
          "Id-": id, Name: d.name, Manufacturer: "Melodious", Model: "Wake on LAN",
          DeviceTypeDisplayName: "Home Appliance", DeviceType: 44, Transport: 64, Icon: 44,
          Tokens: tokens,
          AutoDetectedDevice: { Id: `melodious-wol-${id}` },
        },
        Commands: [{
          Name: "Wake", "Id-": id * 100 + 1, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: "Wake" }], IsLearned: false,
        }],
        DeviceFeatures: [{
          __type: "PowerFeature",
          "DeviceId-": id,
          Id: 0,
          State: 1,
          PowerTypeId: 1,
          PowerOnActions: [{ __type: "IRPressAction", IRCommandName: "Wake", Order: 0, Duration: null, ActionId: 0 }],
          PowerOffActions: [],
          PowerToggleActions: [],
          PowerOnDelay: 0,
          DefaultPowerOnDelay: 0,
          IsPowerAlwaysOn: false,
          IsPoweredOnBetweenActivities: false,
        }],
      };
      result.added.push(d.name);
    } else {
      entry.Device.Name = d.name;
      entry.Device.Tokens = tokens;
      result.updated.push(d.name);
    }
    kept.push(entry);
    result.devices.push({ entity: d.entity, deviceId: String(entry.Device["Id-"]), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!seenIds.has(token)) result.removed.push(entry.Device.Name);
  }
  if (!params.dryRun) {
    state.deviceList.DevicesWithFeatures = kept;
    state.revision = newRevision();
  }
  result.changed = result.added.length > 0 || result.updated.length > 0 || result.removed.length > 0;
  logEvent({ type: "wol-devices", ...result });
  sendJson(res, 200, result);
}

function handleWolCmd(res, params) {
  const command = String(params.command ?? "");
  if (!/^(wake|poweron)$/i.test(command)) {
    sendJson(res, 400, { ok: false, error: "unsupported Wake on LAN command; only Wake is supported" });
    return;
  }
  const mac = normalizeSwitch2Mac(params.mac, "MAC address");
  if (mac.error) {
    sendJson(res, 400, { ok: false, error: mac.error });
    return;
  }
  logEvent({
    type: "wol-wake",
    source: "cmd",
    device: String(params.device ?? ""),
    command,
    mac: mac.mac,
  });
  sendJson(res, 200, { ok: true });
}

/* Native LG webOS TV simulator (mirrors codex_webos + CommitWebOsDevices). */
const WEBOS_BASE_COMMANDS = [
  "PowerOff", "PowerToggle",
  "VolumeUp", "VolumeDown", "Mute",
  "Play", "Pause", "PlayPause", "Stop",
  "Back",
  "DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select",
  "Menu", "Home", "Guide", "Info", "Exit",
  "ChannelUp", "ChannelDown",
  "Red", "Green", "Yellow", "Blue",
  "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
  "Dash", "Record",
  "Input HDMI 1", "Input HDMI 2", "Input HDMI 3", "Input HDMI 4",
];
const WEBOS_DEFAULT_INPUTS = [
  { id: "HDMI_1", label: "HDMI 1" },
  { id: "HDMI_2", label: "HDMI 2" },
  { id: "HDMI_3", label: "HDMI 3" },
  { id: "HDMI_4", label: "HDMI 4" },
];
const WEBOS_DEFAULT_APPS = [
  { id: "netflix", title: "Netflix", command: "App Netflix" },
  { id: "youtube.leanback.v4", title: "YouTube", command: "App YouTube" },
  { id: "cdp-30", title: "Plex", command: "App Plex" },
  { id: "amazon", title: "Prime Video", command: "App Prime Video" },
];
const simWebOs = {
  tvs: new Map(), // id -> { id, name, host, mac, proto, paired, connected, pointerReady, volume, muted, activeInput, inputs, apps, _key }
  pair: { state: "idle", tvId: "", host: "", name: "", error: "" },
  nextPairMode: "accept", // accept | deny
};

function simWebOsPublicTv(tv) {
  // Never expose _key in any API response.
  return {
    id: tv.id,
    name: tv.name,
    host: tv.host,
    mac: tv.mac,
    proto: tv.proto || "auto",
    paired: Boolean(tv.paired),
    connected: Boolean(tv.connected),
    pointerReady: Boolean(tv.pointerReady),
    volume: tv.volume,
    muted: Boolean(tv.muted),
    activeInput: tv.activeInput || "",
    inputs: tv.inputs || [],
    apps: tv.apps || [],
    error: tv.connected ? "" : (tv.error || "TV is off or unreachable"),
  };
}

function handleWebOsSave(res, params) {
  const id = String(params.id ?? "").trim() || makeWebOsId(simWebOs.tvs.keys());
  if (!/^webos[0-9a-f]{8,16}$/.test(id)) {
    sendJson(res, 200, { ok: false, error: "Invalid webOS TV id." });
    return;
  }
  const host = normalizeWebOsHost(params.host);
  if (!host) {
    sendJson(res, 200, { ok: false, error: "Enter the TV's IPv4 address, such as 192.168.1.40." });
    return;
  }
  const macRes = normalizeWebOsMac(params.mac ?? "");
  if (macRes.error) {
    sendJson(res, 200, { ok: false, error: macRes.error });
    return;
  }
  const name = String(params.name ?? "").trim() || "LG webOS TV";
  const prev = simWebOs.tvs.get(id);
  const tv = prev ? { ...prev, name, host, mac: macRes.mac } : {
    id,
    name,
    host,
    mac: macRes.mac,
    proto: "auto",
    paired: false,
    connected: false,
    pointerReady: false,
    volume: 25,
    muted: false,
    activeInput: "HDMI_1",
    inputs: [],
    apps: [],
    _key: "",
  };
  simWebOs.tvs.set(id, tv);
  sendJson(res, 200, { ok: true, tv: simWebOsPublicTv(tv) });
}

function handleWebOsPairStart(res, params) {
  const id = String(params.id ?? "").trim();
  const prev = id ? simWebOs.tvs.get(id) : null;
  const host = normalizeWebOsHost(params.host || prev?.host || "");
  if (!host) {
    sendJson(res, 200, { ok: false, error: "Enter the TV's IPv4 address, such as 192.168.1.40." });
    return;
  }
  const macRes = normalizeWebOsMac(params.mac ?? prev?.mac ?? "");
  if (macRes.error) {
    sendJson(res, 200, { ok: false, error: macRes.error });
    return;
  }
  const tvId = prev ? prev.id : (id && /^webos[0-9a-f]{8,16}$/.test(id) ? id : makeWebOsId(simWebOs.tvs.keys()));
  const name = String(params.name || prev?.name || "LG webOS TV").trim();
  const deny = params.simulateDeny === true || simWebOs.nextPairMode === "deny";
  if (deny) {
    simWebOs.pair = {
      state: "denied",
      tvId,
      host,
      name,
      paired: false,
      error: "Pairing was declined on the TV. Try again and choose Accept on the TV.",
    };
  } else {
    const tv = prev ? { ...prev, name, host, mac: macRes.mac } : {
      id: tvId,
      name,
      host,
      mac: macRes.mac,
      proto: "auto",
      volume: 25,
      muted: false,
      activeInput: "HDMI_1",
    };
    tv.paired = true;
    tv.connected = true;
    tv.pointerReady = true;
    tv.inputs = WEBOS_DEFAULT_INPUTS.map((i) => ({ ...i }));
    tv.apps = WEBOS_DEFAULT_APPS.map((a) => ({ ...a }));
    tv._key = `sim-ephemeral-${tvId}`;
    simWebOs.tvs.set(tvId, tv);
    simWebOs.pair = { state: "paired", tvId, host, name, paired: true, error: "" };
  }
  sendJson(res, 200, { ok: true, state: "prompt", tvId, host, name, paired: Boolean(simWebOs.tvs.get(tvId)?.paired), error: "" });
}

function handleWebOsRefresh(res, params) {
  const id = String(params.id ?? "").trim();
  const tv = simWebOs.tvs.get(id);
  if (!tv) { sendJson(res, 200, { ok: false, error: "No such webOS TV." }); return; }
  if (!tv.connected) { sendJson(res, 200, { ok: false, error: "The TV is not connected. Turn it on first." }); return; }
  tv.inputs = WEBOS_DEFAULT_INPUTS.map((i) => ({ ...i }));
  tv.apps = WEBOS_DEFAULT_APPS.map((a) => ({ ...a }));
  sendJson(res, 200, { ok: true, tv: simWebOsPublicTv(tv) });
}

function handleWebOsCmd(res, params) {
  const id = String(params.device ?? "").trim();
  const command = String(params.command ?? "").trim();
  const tv = simWebOs.tvs.get(id);
  if (!tv) { sendJson(res, 200, { ok: false, error: "Unknown webOS TV." }); return; }
  if (/^poweron$/i.test(command)) {
    if (!tv.mac) {
      sendJson(res, 200, { ok: false, error: `No MAC address configured for Wake-on-LAN on ${tv.name}.` });
      return;
    }
    tv.connected = true;
    logEvent({ type: "webos-cmd", device: id, command: "PowerOn", action: "wol" });
    sendJson(res, 200, { ok: true });
    return;
  }
  if (!tv.paired) {
    sendJson(res, 200, { ok: false, error: `TV ${tv.name} is not paired yet.` });
    return;
  }
  if (!tv.connected) {
    sendJson(res, 200, { ok: false, error: `TV ${tv.name} is not connected (unreachable or turned off).` });
    return;
  }
  if (/^poweroff$/i.test(command)) tv.connected = false;
  if (/^volumeup$/i.test(command)) tv.volume = Math.min(100, tv.volume + 1);
  if (/^volumedown$/i.test(command)) tv.volume = Math.max(0, tv.volume - 1);
  if (/^mute$/i.test(command)) tv.muted = !tv.muted;
  logEvent({ type: "webos-cmd", device: id, command });
  sendJson(res, 200, { ok: true });
}

/* Home-control devices added in the Logitech app (#352). The sim keeps a small
   set with the same answer shape as the hub's, so the Devices page's group and
   its confirm sheet can be exercised without a hub. */
const simHomeControl = [
  {
    id: "hue-00:17:88:01:0d:67:e5:c8-0b",
    name: "Living Room Lamp",
    type: "lamp",
    manufacturer: "Philips",
    model: "LCA007",
    gatewayId: "2f402f80-da50-11e1-9b23-0017884d56a3",
    gatewayName: "Philips hue (192.0.2.47:80)",
    gatewayLastDevice: false,
    alsoClears: [
      "Ha2 on the Elite",
      "the Watch TV start step that turns on Living Room Lamp",
      "the LIGHTS group",
    ],
  },
  {
    id: "hueScene-dbXMkIRGTkJMEMJ",
    name: "Living room: Concentrate",
    type: "extScene",
    manufacturer: "Philips",
    model: "hue",
    gatewayId: "2f402f80-da50-11e1-9b23-0017884d56a3",
    gatewayName: "Philips hue (192.0.2.47:80)",
    gatewayLastDevice: false,
    alsoClears: ["the SCENES group"],
  },
];

function simHomeControlPublic(device) {
  // A removed device stays listed as ignored (#504), with nothing left for a
  // further removal to clear.
  return { ...device, alsoClears: device.ignored ? [] : [...device.alsoClears] };
}

function handleHomeControlRemove(res, params) {
  const id = String(params.deviceId ?? "");
  const index = simHomeControl.findIndex((d) => d.id === id);
  if (!id || index < 0 || simHomeControl[index].ignored) {
    // An unknown or already-removed id is a quiet no-op, like the hub's.
    sendJson(res, 200, { ok: true, localOnly: true, noOp: true, removed: {}, references: [] });
    return;
  }
  const device = simHomeControl[index];
  if (params.dryRun === true) {
    sendJson(res, 200, {
      ok: true, localOnly: true, dryRun: true,
      deviceId: id, name: device.name, alsoClears: device.alsoClears,
      gatewayLastDevice: device.gatewayLastDevice,
    });
    return;
  }
  device.ignored = true;
  sendJson(res, 200, {
    ok: true, localOnly: true, reloaded: true, ignored: true,
    deviceId: id, name: device.name,
    removed: { groups: [], maps: [], buttons: [], programs: [] },
    references: [], alsoClears: device.alsoClears,
    gatewayRemoved: device.gatewayLastDevice ? device.gatewayId : null,
  });
}

function handleHomeControlRestore(res, params) {
  const id = String(params.deviceId ?? "");
  const device = simHomeControl.find((d) => d.id === id);
  if (!id || !device || !device.ignored) {
    sendJson(res, 200, { ok: true, localOnly: true, noOp: true, restored: false, removed: {}, references: [] });
    return;
  }
  delete device.ignored;
  sendJson(res, 200, {
    ok: true, localOnly: true, restored: true, reloaded: true,
    deviceId: id, name: device.name,
    removed: {}, references: [], alsoClears: [],
  });
}

function handleWebOsDevices(res, params) {
  const list = Array.isArray(params.devices) ? params.devices : null;
  if (!list) {
    sendJson(res, 400, { ok: false, error: "devices must be an array" });
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(isWebOsEntry).map((e) => [webOsIdOf(e), e]));
  const others = entries.filter((e) => !isWebOsEntry(e));
  const otherNames = new Set(others.map((e) => String(e.Device?.Name ?? "").toLowerCase()));
  const seenIds = new Set();
  const seenNames = new Set();
  const normalized = [];
  for (const d of list) {
    if ("clientKey" in (d || {}) || "client_key" in (d || {}) || "client-key" in (d || {})) {
      sendJson(res, 422, { ok: false, localOnly: true, error: "client-key must never be stored in hub device config" });
      return;
    }
    const entity = String(d?.entity ?? "");
    if (!/^webos[0-9a-f]+$/.test(entity)) {
      sendJson(res, 422, { ok: false, localOnly: true, error: "device needs a webOS TV id such as webos1a2b3c4d" });
      return;
    }
    if (seenIds.has(entity)) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `${entity} is listed twice` });
      return;
    }
    seenIds.add(entity);
    const nameErr = webOsNameProblem(d?.name);
    if (nameErr) {
      sendJson(res, 422, { ok: false, localOnly: true, error: nameErr });
      return;
    }
    const name = String(d.name).trim();
    if (seenNames.has(name.toLowerCase()) || otherNames.has(name.toLowerCase())) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `another device is already named ${name}` });
      return;
    }
    seenNames.add(name.toLowerCase());
    const host = normalizeWebOsHost(d?.host);
    if (!host) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `${entity}: host must be a valid IPv4 address` });
      return;
    }
    const macRes = normalizeWebOsMac(d?.mac ?? "");
    if (macRes.error) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `${entity}: ${macRes.error}` });
      return;
    }
    normalized.push({
      entity,
      name,
      host,
      mac: macRes.mac,
      paired: Boolean(d?.paired),
      inputs: Array.isArray(d?.inputs) ? d.inputs : null,
      apps: Array.isArray(d?.apps) ? d.apps : null,
    });
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of normalized) {
    let entry = owned.get(d.entity);
    const id = entry ? entry.Device["Id-"] : nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
    const cmdNames = d.mac ? ["PowerOn", ...WEBOS_BASE_COMMANDS] : [...WEBOS_BASE_COMMANDS];
    const inputs = d.inputs ?? (entry
      ? (entry.DeviceFeatures?.find((f) => f.__type === "InputFeature")?.Inputs ?? []).map((inp) => ({
          name: inp.InputName,
          command: inp.Actions?.[0]?.IRCommandName,
        })).filter((x) => x.name && x.command)
      : [
          { name: "HDMI 1", command: "Input HDMI 1" },
          { name: "HDMI 2", command: "Input HDMI 2" },
          { name: "HDMI 3", command: "Input HDMI 3" },
          { name: "HDMI 4", command: "Input HDMI 4" },
        ]);
    const prevApps = entry
      ? (entry.Commands ?? []).filter((c) => String(c.Name ?? "").startsWith("App ")).map((c) => ({
          name: c.Name,
          value: c.Parameters?.find((p) => p.Key === "{c}")?.Value || c.Name,
        }))
      : [];
    const apps = d.apps
      ? d.apps.map((a) => ({ name: a.name, value: a.id ? `app:${a.id}` : a.name }))
      : prevApps;
    const cmds = cmdNames.map((n, i) => ({
      Name: n, "Id-": id * 100 + i + 1, TransportType: 64, KeyCode: "", Raw: null,
      Parameters: [{ Key: "{c}", Value: n }], IsLearned: false,
    }));
    const have = new Set(cmdNames.map((n) => n.toLowerCase()));
    for (const a of apps) {
      if (!have.has(a.name.toLowerCase())) {
        cmds.push({
          Name: a.name, "Id-": id * 100 + cmds.length + 1, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: a.value }], IsLearned: false,
        });
        have.add(a.name.toLowerCase());
      }
    }
    const powerFeature = d.mac
      ? {
          __type: "PowerFeature", "DeviceId-": id, Id: 0, State: 1, PowerTypeId: 1,
          PowerOnActions: [{ __type: "IRPressAction", IRCommandName: "PowerOn", Order: 0, Duration: null, ActionId: 0 }],
          PowerOffActions: [{ __type: "IRPressAction", IRCommandName: "PowerOff", Order: 0, Duration: null, ActionId: 0 }],
          PowerToggleActions: [],
          PowerOnDelay: 0, DefaultPowerOnDelay: 0, IsPowerAlwaysOn: false, IsPoweredOnBetweenActivities: false,
        }
      : {
          __type: "PowerFeature", "DeviceId-": id, Id: 0, State: 1, PowerTypeId: 2,
          PowerOnActions: [], PowerOffActions: [],
          PowerToggleActions: [{ __type: "IRPressAction", IRCommandName: "PowerToggle", Order: 0, Duration: null, ActionId: 0 }],
          PowerOnDelay: 0, DefaultPowerOnDelay: 0, IsPowerAlwaysOn: false, IsPoweredOnBetweenActivities: false,
        };
    const inputFeature = {
      __type: "InputFeature", "DeviceId-": id, Id: 0, State: 1, InputType: inputs.length ? 1 : 0, InputDelay: 0,
      Inputs: inputs.map((inp, idx) => ({
        InputName: inp.name, InputOrder: idx,
        Actions: [{ __type: "IRPressAction", IRCommandName: inp.command, Order: 0, Duration: null, ActionId: 0 }],
      })),
    };
    const tokens = {
      Parameters: [
        { Key: "{d}", Value: d.entity },
        { Key: "{host}", Value: d.host },
        { Key: "{mac}", Value: d.mac },
        { Key: "{keySlot}", Value: d.paired ? "set" : "unset" },
      ],
    };
    const nextEntry = {
      Device: {
        "Id-": id, Name: d.name, Manufacturer: "LG", Model: "webOS TV",
        DeviceTypeDisplayName: "Television", DeviceType: 1, Transport: 64, Icon: 1,
        Tokens: tokens,
        AutoDetectedDevice: { Id: `melodious-webos-${id}` },
      },
      Commands: cmds,
      DeviceFeatures: [powerFeature, inputFeature],
    };
    if (!entry) result.added.push(d.name);
    else result.updated.push(d.name);
    kept.push(nextEntry);
    result.devices.push({ entity: d.entity, deviceId: String(id), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!seenIds.has(token)) result.removed.push(entry.Device.Name);
  }
  if (!params.dryRun) {
    state.deviceList.DevicesWithFeatures = kept;
    state.revision = newRevision();
  }
  result.changed = result.added.length > 0 || result.updated.length > 0 || result.removed.length > 0;
  logEvent({ type: "webos-devices", ...result });
  sendJson(res, 200, result);
}


/* Roku simulator (mirrors com.melodious.roku + CommitRokuDevices). */
const ROKU_BASE_COMMANDS = [
  "PowerOn", "PowerOff", "Home", "Back", "DirectionUp", "DirectionDown",
  "DirectionLeft", "DirectionRight", "Select", "Info", "Search",
  "InstantReplay", "Backspace", "Enter", "PlayPause", "FastForward",
  "Rewind", "ChannelUp", "ChannelDown", "VolumeUp", "VolumeDown", "Mute",
  "FindRemote", "Input Tuner", "Input HDMI 1", "Input HDMI 2",
  "Input HDMI 3", "Input HDMI 4", "Input AV 1",
];
const ROKU_DEFAULT_INPUTS = [
  { name: "Tuner", command: "Input Tuner" },
  { name: "HDMI 1", command: "Input HDMI 1" },
  { name: "HDMI 2", command: "Input HDMI 2" },
  { name: "HDMI 3", command: "Input HDMI 3" },
  { name: "HDMI 4", command: "Input HDMI 4" },
  { name: "AV 1", command: "Input AV 1" },
];
const ROKU_DEFAULT_APPS = [
  { id: "12", title: "Netflix", command: "App Netflix" },
  { id: "8378", title: "Roku Channel", command: "App Roku Channel" },
  { id: "99988", title: "YouTube", command: "App YouTube" },
];
const simRoku = {
  roks: new Map(), // id -> record (the worker's vault, in the sim)
  pair: { state: "idle", tvId: "", host: "", name: "", paired: false, error: "" },
};

function simRokuPublic(rk) {
  return {
    id: rk.id,
    name: rk.name,
    host: rk.host,
    mac: rk.mac,
    serial: rk.serial,
    vendor: rk.vendor,
    model: rk.model,
    paired: true,
    connected: Boolean(rk.connected),
    reachable: Boolean(rk.connected),
    isTv: Boolean(rk.isTv),
    power: rk.power || "unknown",
    app: rk.app || "",
    appId: rk.appId || "",
    appCount: (rk.apps || []).length,
    keysSent: rk.keysSent || 0,
    error: rk.connected ? "" : (rk.error || "Roku is off or unreachable"),
    apps: rk.apps || [],
  };
}

function handleRokuPairStart(res, params) {
  const host = normalizeRokuHost(params.host || "");
  if (!host) {
    sendJson(res, 200, { ok: false, error: "Enter the Roku's IPv4 address, such as 192.168.1.40." });
    return;
  }
  const macRes = normalizeRokuMac(params.mac ?? "");
  if (macRes.error) {
    sendJson(res, 200, { ok: false, error: macRes.error });
    return;
  }
  const name = String(params.name || "Roku").trim();
  if (host === "192.168.1.99") {
    simRoku.pair = {
      state: "failed", tvId: "", host, name, paired: false,
      error: `The Roku at ${host} isn't answering. Check it is on, on the same network as the hub, and the address is right.`,
    };
    sendJson(res, 200, { ok: true, state: "connecting", tvId: "", host, name, paired: false, error: "" });
    return;
  }
  let rk = [...simRoku.roks.values()].find((t) => t.host === host) || null;
  if (!rk) {
    rk = {
      id: makeRokuId(simRoku.roks.keys()),
      name,
      host,
      mac: macRes.mac || "B0:A7:37:96:4D:FB",
      serial: "1GU48T017973",
      vendor: "Roku",
      model: "Roku Ultra",
      isTv: false,
      power: "on",
      app: "Netflix",
      appId: "12",
      connected: true,
      keysSent: 0,
      apps: ROKU_DEFAULT_APPS.map((a) => ({ ...a })),
    };
    simRoku.roks.set(rk.id, rk);
  } else {
    rk.name = name || rk.name;
    rk.host = host;
    if (macRes.mac) rk.mac = macRes.mac;
    rk.connected = true;
    rk.apps = ROKU_DEFAULT_APPS.map((a) => ({ ...a }));
  }
  simRoku.pair = { state: "paired", tvId: rk.id, host, name: rk.name, paired: true, error: "" };
  sendJson(res, 200, { ok: true, state: "connecting", tvId: "", host, name, paired: false, error: "" });
}

function handleRokuRefresh(res, params) {
  const id = String(params.id ?? "").trim();
  const rk = simRoku.roks.get(id);
  if (!rk) { sendJson(res, 200, { ok: false, error: "No such Roku device." }); return; }
  if (!rk.connected) { sendJson(res, 200, { ok: false, error: "The Roku isn't answering. Check it is on and on the same network as the hub." }); return; }
  rk.apps = ROKU_DEFAULT_APPS.map((a) => ({ ...a }));
  sendJson(res, 200, { ok: true, roku: simRokuPublic(rk) });
}

function handleRokuDevices(res, params) {
  const list = Array.isArray(params.devices) ? params.devices : null;
  if (!list) {
    sendJson(res, 400, { ok: false, error: "devices must be an array" });
    return;
  }
  const entries = deviceEntries();
  const owned = new Map(entries.filter(isRokuEntry).map((e) => [rokuIdOf(e), e]));
  const others = entries.filter((e) => !isRokuEntry(e));
  const otherNames = new Set(others.map((e) => String(e.Device?.Name ?? "").toLowerCase()));
  const seenIds = new Set();
  const seenNames = new Set();
  const normalized = [];
  for (const d of list) {
    const entity = String(d?.entity ?? "");
    if (!/^roku[0-9a-f]+$/.test(entity)) {
      sendJson(res, 422, { ok: false, localOnly: true, error: "device needs a Roku id such as roku1a2b3c4d" });
      return;
    }
    if (seenIds.has(entity)) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `${entity} is listed twice` });
      return;
    }
    seenIds.add(entity);
    const nameErr = rokuNameProblem(d?.name);
    if (nameErr) {
      sendJson(res, 422, { ok: false, localOnly: true, error: nameErr });
      return;
    }
    const name = String(d.name).trim();
    if (seenNames.has(name.toLowerCase()) || otherNames.has(name.toLowerCase())) {
      sendJson(res, 422, { ok: false, localOnly: true, error: `another device is already named ${name}` });
      return;
    }
    seenNames.add(name.toLowerCase());
    let apps = null;
    if (Array.isArray(d?.apps)) {
      if (d.apps.length > 96) {
        sendJson(res, 422, { ok: false, localOnly: true, error: `${entity}: apps must list at most 96 apps` });
        return;
      }
      apps = [];
      for (const a of d.apps) {
        const aname = String(a?.name ?? "");
        const aid = String(a?.id ?? "");
        if (!/^App [\w][\w _.+-]*$/.test(aname) || aname.length > 48 || !/^[\w-]+$/.test(aid)) {
          sendJson(res, 422, { ok: false, localOnly: true, error: `${entity}: app needs a name like 'App Netflix' and an app id` });
          return;
        }
        apps.push({ name: aname, value: `app:${aid}` });
      }
      if (ROKU_BASE_COMMANDS.length + apps.length > 128) {
        sendJson(res, 422, { ok: false, localOnly: true, error: `${entity}: too many commands` });
        return;
      }
    }
    normalized.push({ entity, name, apps });
  }
  const result = { ok: true, localOnly: true, added: [], updated: [], removed: [], unchanged: [], devices: [] };
  const kept = [...others];
  for (const d of normalized) {
    let entry = owned.get(d.entity);
    const id = entry ? entry.Device["Id-"] : nextId([...entries, ...kept].map((e) => e.Device?.["Id-"]), 39000000);
    const prevApps = entry
      ? (entry.Commands ?? []).filter((c) => String(c.Name ?? "").startsWith("App ")).map((c) => ({
          name: c.Name,
          value: c.Parameters?.find((p) => p.Key === "{c}")?.Value || c.Name,
        }))
      : [];
    const apps = d.apps ?? prevApps;
    const cmds = ROKU_BASE_COMMANDS.map((n, i) => ({
      Name: n, "Id-": id * 100 + i + 1, TransportType: 64, KeyCode: "", Raw: null,
      Parameters: [{ Key: "{c}", Value: n }], IsLearned: false,
    }));
    const have = new Set(ROKU_BASE_COMMANDS.map((n) => n.toLowerCase()));
    for (const a of apps) {
      if (!have.has(a.name.toLowerCase())) {
        cmds.push({
          Name: a.name, "Id-": id * 100 + cmds.length + 1, TransportType: 64, KeyCode: "", Raw: null,
          Parameters: [{ Key: "{c}", Value: a.value }], IsLearned: false,
        });
        have.add(a.name.toLowerCase());
      }
    }
    const press = (irCommandName) => [{ __type: "IRPressAction", IRCommandName: irCommandName, Order: 0, Duration: null, ActionId: 0 }];
    const powerFeature = {
      __type: "PowerFeature", "DeviceId-": id, Id: 0, State: 1, PowerTypeId: 1,
      PowerOnActions: press("PowerOn"),
      PowerOffActions: press("PowerOff"),
      PowerToggleActions: [],
      PowerOnDelay: 0, DefaultPowerOnDelay: 0, IsPowerAlwaysOn: false, IsPoweredOnBetweenActivities: false,
    };
    const inputFeature = {
      __type: "InputFeature", "DeviceId-": id, Id: 0, State: 1, InputType: 1, InputDelay: 0,
      Inputs: ROKU_DEFAULT_INPUTS.map((inp, idx) => ({
        InputName: inp.name, InputOrder: idx,
        Actions: [{ __type: "IRPressAction", IRCommandName: inp.command, Order: 0, Duration: null, ActionId: 0 }],
      })),
    };
    const tokens = { Parameters: [{ Key: "{d}", Value: d.entity }] };
    const nextEntry = {
      Device: {
        "Id-": id, Name: d.name, Manufacturer: "Roku", Model: "Roku",
        DeviceTypeDisplayName: "Television", DeviceType: 1, Transport: 64, Icon: 1,
        Tokens: tokens,
        AutoDetectedDevice: { Id: `melodious-roku-${id}` },
      },
      Commands: cmds,
      DeviceFeatures: [powerFeature, inputFeature],
    };
    if (!entry) result.added.push(d.name);
    else result.updated.push(d.name);
    kept.push(nextEntry);
    result.devices.push({ entity: d.entity, deviceId: String(id), name: d.name });
  }
  for (const [token, entry] of owned) {
    if (!seenIds.has(token)) result.removed.push(entry.Device.Name);
  }
  if (!params.dryRun) {
    state.deviceList.DevicesWithFeatures = kept;
    state.revision = newRevision();
  }
  result.changed = result.added.length > 0 || result.updated.length > 0 || result.removed.length > 0;
  logEvent({ type: "roku-devices", ...result });
  sendJson(res, 200, result);
}

// DevicesWithFeatures as the array the hub appends to.
function deviceEntries() {
  if (!Array.isArray(state.deviceList.DevicesWithFeatures)) state.deviceList.DevicesWithFeatures = [];
  return state.deviceList.DevicesWithFeatures;
}

function escapeHtml(value) {
  return String(value ?? "").replace(/[&<>"']/g, (c) =>
    ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
}

function sendMsgPage(res, status, message) {
  const body = "<!doctype html><html><head><title>Harmony Hub Control</title></head><body>" +
    `<div class='msg'>${escapeHtml(message)}</div></body></html>\n`;
  res.writeHead(status, {
    "Content-Type": "text/html; charset=utf-8",
    "Content-Length": Buffer.byteLength(body),
    "Cache-Control": "no-store"
  });
  res.end(body);
}

function deviceCommands(entry) {
  if (!Array.isArray(entry.Commands)) entry.Commands = [];
  return entry.Commands;
}

function hasCommand(entry, name) {
  return deviceCommands(entry).some((c) => String(c?.Name ?? "") === name);
}

// isHaDevice() in the web app (remote-model.js): the melodious-ha- tag, or a
// Home Assistant manufacturer on a device the other melodious writers don't own.
function isHaDeviceEntry(entry) {
  const autoId = String(entry?.Device?.AutoDetectedDevice?.Id ?? "");
  if (autoId.startsWith("melodious-androidtv-") || autoId.startsWith("melodious-switch2-") ||
      autoId.startsWith("melodious-webos-") || autoId.startsWith("melodious-roku-") || autoId.startsWith("melodious-bt-")) return false;
  if (autoId.startsWith("melodious-ha-")) return true;
  return String(entry?.Device?.Manufacturer ?? "").toLowerCase().includes("home assistant");
}

// New ids continue after the largest one in use, from the hub's floor.
function nextId(values, floor) {
  const max = values.reduce((m, v) => Math.max(m, Number(v) || 0), 0);
  return Math.max(max + 1, floor);
}

function nextCommandId() {
  return nextId(devicesWithFeatures().flatMap((e) => deviceCommands(e).map((c) => c?.["Id-"])), 39000000);
}

// build_nec_keycode()
function necKeycode(hex, protocolId) {
  const clean = String(hex ?? "").trim().replace(/^0x/i, "");
  if (!/^[0-9a-fA-F]{1,8}$/.test(clean)) return null;
  const value = parseInt(clean, 16).toString(16).toUpperCase().padStart(8, "0");
  return protocolId === 679
    ? `G:MemorexO1 32 Bit:()(0x${value})():3`
    : `G:Toshiba 32 Bit:(0x${value})(Repeat)():3`;
}

/* The signal of /ir/command, /ir/update-command and /api/ir-test-learned:
   { mode, protocolId, code, raw } or { error }. "auto" keeps the first of
   keycode, NEC and raw that was given (analyze_capture_storage). */
function irSignal(params, defaultMode) {
  let mode = String(params.mode ?? "").trim() || defaultMode;
  let protocolId = parseInt(params.protocol, 10);
  if (!(protocolId > 0)) protocolId = 2;
  const keycode = String(params.keycode ?? "").trim();
  const nec = String(params.nec ?? "").trim();
  const raw = String(params.raw ?? "").trim();
  if (mode === "auto") {
    if (keycode) mode = "keycode";
    else if (nec) mode = "nec";
    else if (raw) mode = "raw";
    else return { error: "No IR signal was captured; hold the remote closer and try again." };
  }
  if (mode === "raw") {
    if (!raw) return { error: "Raw command data is required." };
    // The hub refuses anything that is not Harmony timing text: a
    // timing-less ir.cap status envelope can never fire.
    if (!/^F[0-9A-F]+(?:[PS][0-9A-F]+)+$/.test(raw)) {
      return { error: "That is not IR timing data, so it was not stored." };
    }
    return { mode, protocolId, code: "", raw };
  }
  if (mode === "nec") {
    const code = necKeycode(nec, protocolId);
    return code ? { mode: "keycode", protocolId, code, raw: "" } : { error: "NEC value must be 1-8 hex digits." };
  }
  return keycode
    ? { mode: "keycode", protocolId, code: keycode, raw: "" }
    : { error: defaultMode === "auto" ? "KeyCode is required." : "Harmony compact code is required." };
}

// build_ir_command_json()
function irCommand(id, name, signal) {
  const raw = signal.mode === "raw";
  return {
    Raw: raw ? signal.raw : null,
    "Id-": id,
    KeyCode: raw ? "" : signal.code,
    DateTaught: `/Date(${Math.floor(Date.now() / 1000)}000+0000)/`,
    FunctionId: null,
    Parameters: null,
    Name: name,
    FunctionGroupId: 0,
    TransportType: 1,
    ProtocolId: raw ? null : signal.protocolId,
    CommandTypeId: "",
    IsLearned: true
  };
}

// add_ir_command(): returns { ok, msg }.
function addIrCommand(deviceId, name, params) {
  if (!safeLabel(deviceId) || !safeLabel(name)) return { ok: false, msg: "Device and command name are required." };
  const signal = irSignal(params, "auto");
  if (signal.error) return { ok: false, msg: signal.error };
  const entry = findDeviceEntry(deviceId);
  if (!entry) return { ok: false, msg: `Device ${deviceId} not found.` };
  if (deviceCommands(entry).length >= LIMITS.storedCommands) {
    return { ok: false, msg: `Device ${deviceId} already has the local storage limit of ${LIMITS.storedCommands} commands.` };
  }
  if (hasCommand(entry, name)) return { ok: false, msg: `Command ${name} already exists on device ${deviceId}.` };
  deviceCommands(entry).push(irCommand(nextCommandId(), name, signal));
  return { ok: true, msg: `Saved command ${name} on device ${deviceId}.` };
}

function deleteIrCommand(deviceId, name) {
  const entry = findDeviceEntry(deviceId);
  if (!entry) return { ok: false, msg: `Device ${deviceId} not found.` };
  const list = deviceCommands(entry);
  const index = list.findIndex((c) => String(c?.Name ?? "") === name);
  if (index < 0) return { ok: false, msg: `Command ${name} not found on device ${deviceId}.` };
  list.splice(index, 1);
  return { ok: true, msg: `Deleted command ${name} from device ${deviceId}.` };
}

// harmony_device_type_id()
function deviceTypeId(type) {
  const t = String(type).toLowerCase();
  if (t === "amplifier") return 19;
  if (t === "television" || t === "tv") return 2;
  if (t === "media player") return 22;
  if (t === "game console") return 32;
  return 44;
}

// create_ir_device_ex(): returns { ok, msg, id }.
function createIrDevice({ name, manufacturer, model, type }) {
  if (![name, manufacturer, model, type].every(safeLabel)) {
    return { ok: false, msg: "Device fields cannot be empty or contain control characters." };
  }
  let id = nextId(devicesWithFeatures().map((e) => e?.Device?.["Id-"]), 90000000);
  while (simContent.has(`CD_${id}`)) id += 1; // a deleted device's list is still there
  const typeId = deviceTypeId(type);
  deviceEntries().push({
    Device: {
      "Id-": id,
      Name: name,
      Manufacturer: manufacturer,
      Model: model,
      DeviceType: typeId,
      DeviceTypeDisplayName: type,
      Icon: typeId,
      Transport: 1,
      ControlPort: 7,
      InterKeyDelay: 300,
      InterDeviceDelay: 500,
      PressMinRepeats: 3,
      DeviceAddedDate: `/Date(${Math.floor(Date.now() / 1000)}000+0000)/`
    },
    Commands: [],
    DeviceFeatures: []
  });
  return { ok: true, msg: `Created IR device ${name} (${id}).`, id: String(id) };
}

function labDevice() {
  return devicesWithFeatures().find((e) => e?.Device?.Name === LAB_DEVICE_NAME) ?? null;
}

// ensure_lab_target_device()
function ensureLabDevice() {
  const found = labDevice();
  if (found) {
    const id = String(found.Device["Id-"]);
    return { ok: true, id, created: false, msg: `Using existing ${LAB_DEVICE_NAME} (${id}).` };
  }
  const made = createIrDevice({ name: LAB_DEVICE_NAME, manufacturer: "Local", model: "Command Sweep", type: "HomeAppliance" });
  return { ...made, created: made.ok };
}

// resource_references_device(): any "DeviceId-" naming it, in activities or maps.
function referencesDevice(value, id) {
  if (Array.isArray(value)) return value.some((item) => referencesDevice(item, id));
  if (!value || typeof value !== "object") return false;
  return Object.entries(value).some(([key, item]) =>
    key === "DeviceId-" ? String(item) === id : referencesDevice(item, id));
}

function handleIrForm(res, pathname, body) {
  const params = formFields(body);
  const deviceId = String(params.deviceId ?? "");
  let result;
  switch (pathname) {
    case "/ir/new-device":
      result = createIrDevice(params);
      break;
    case "/ir/device": {
      const fields = ["name", "manufacturer", "model", "type"].map((k) => String(params[k] ?? ""));
      const entry = findDeviceEntry(deviceId);
      if (!safeLabel(deviceId) || !fields.every(safeLabel)) {
        result = { ok: false, msg: "Device fields cannot be empty or contain control characters." };
      } else if (!entry) {
        result = { ok: false, msg: `Failed to update device ${deviceId}.` };
      } else {
        [entry.Device.Name, entry.Device.Manufacturer, entry.Device.Model, entry.Device.DeviceTypeDisplayName] = fields;
        result = { ok: true, msg: `Updated device ${deviceId}.` };
      }
      break;
    }
    case "/ir/delete-device": {
      const id = /^\d+$/.test(deviceId) && Number(deviceId) > 0 ? deviceId : "";
      const index = devicesWithFeatures().findIndex((e) => String(e?.Device?.["Id-"]) === id);
      if (!id || index < 0) {
        sendMsgPage(res, 404, `Device ${deviceId} not found.`);
        return;
      }
      if ([state.activityList, state.mapList, state.functionList].some((list) => referencesDevice(list, id))) {
        sendMsgPage(res, 409,
          `Device ${deviceId} is still used by an activity or a remote button map. Remove it from those first, then delete it.`);
        return;
      }
      devicesWithFeatures().splice(index, 1);
      result = { ok: true, msg: `Deleted device ${deviceId}.` };
      break;
    }
    case "/ir/command":
      result = addIrCommand(deviceId, String(params.name ?? ""), params);
      break;
    case "/ir/update-command": {
      const oldName = String(params.oldName ?? "");
      const name = String(params.name ?? "");
      const entry = findDeviceEntry(deviceId);
      if (entry && isHaDeviceEntry(entry)) {
        sendMsgPage(res, 400, "Commands for this device come from Home Assistant. Rename them there.");
        return;
      }
      const list = entry ? deviceCommands(entry) : [];
      const index = list.findIndex((c) => String(c?.Name ?? "") === oldName);
      const signal = irSignal(params, "keycode");
      if (!safeLabel(deviceId) || !safeLabel(oldName) || !safeLabel(name)) {
        result = { ok: false, msg: "Device, current command name, and new command name are required." };
      } else if (index < 0) {
        result = { ok: false, msg: `Command ${oldName} was not found on device ${deviceId}.` };
      } else if (name !== oldName && hasCommand(entry, name)) {
        result = { ok: false, msg: `Command ${name} already exists on device ${deviceId}.` };
      } else if (signal.error) {
        result = { ok: false, msg: signal.error };
      } else {
        list[index] = irCommand(Number(list[index]["Id-"]) || nextCommandId(), name, signal);
        result = { ok: true, msg: `Updated command ${name} on device ${deviceId}.` };
      }
      break;
    }
    case "/ir/delete-command":
      result = deleteIrCommand(deviceId, String(params.command ?? ""));
      break;
    default:
      sendError(res, 404, "not found");
      return;
  }
  if (result.ok) logEvent({ kind: "ir-setup", route: pathname, deviceId: result.id ?? deviceId });
  sendMsgPage(res, 200, result.msg);
}

/* /api/capture hears nothing (the sim has no IR receiver) unless
   POST /api/sim/capture-next armed one sample NEC frame for the next call. */
function handleCapture(res) {
  if (captureArmed) {
    captureArmed = false;
    sendJson(res, 200, {
      ok: true,
      raw: "",
      mode: "nec",
      protocolId: 2,
      keycode: "",
      nec: "0x00FF02FD",
      analysis: "NEC 32-bit frame (simulated sample)"
    });
    return;
  }
  sendJson(res, 200, {
    ok: true,
    raw: "",
    mode: "",
    protocolId: 0,
    keycode: "",
    nec: "",
    analysis: "SIMULATED HUB — no IR receiver"
  });
}

// render_ir_test_learned_json(): add a temporary command, "send" it, remove it.
function handleIrTestLearned(res, body) {
  const params = formFields(body);
  const deviceId = String(params.deviceId ?? "");
  if (!safeLabel(deviceId)) {
    sendError(res, 400, "choose a device before testing");
    return;
  }
  if (!params.raw && !params.keycode && !params.nec) {
    sendError(res, 400, "learn or enter a signal before testing");
    return;
  }
  const temp = `Signal Test ${Math.floor(Date.now() / 1000)} ${process.pid % 10000}`;
  const added = addIrCommand(deviceId, temp, { protocol: "2", ...params, mode: params.mode || "auto" });
  const cleanup = added.ok ? deleteIrCommand(deviceId, temp) : { ok: false, msg: "" };
  if (added.ok) logEvent({ kind: "ir-test", deviceId, command: temp });
  sendJson(res, added.ok ? 200 : 400, {
    ok: added.ok,
    deviceId,
    tempCommand: added.ok ? temp : "",
    addMessage: added.msg,
    reply: added.ok ? "sim sent" : "",
    cleanupOk: cleanup.ok,
    cleanupMessage: cleanup.msg
  });
}

// render_ir_batch_send_json(): one request sends a chunk, newline-separated.
async function handleIrBatchSend(res, params) {
  const deviceId = String(params.deviceId ?? "");
  const runId = String(params.runId ?? "");
  if (!safeLabel(deviceId)) {
    sendError(res, 400, "invalid IR batch device");
    return;
  }
  if (runId && !/^[A-Za-z0-9_.-]{1,96}$/.test(runId)) {
    sendError(res, 400, "invalid IR run id");
    return;
  }
  const dryRun = params.dryRun === "1" || String(params.dryRun).toLowerCase() === "true";
  const delayMs = Math.min(10000, Math.max(40, parseInt(params.delayMs, 10) || 0));
  const started = Date.now();
  const lines = String(params.commands ?? "").split("\n");
  let sent = 0;
  let skipped = 0;
  let attempted = 0;
  let canceled = false;
  let lastReply = "";
  let i = 0;
  for (; i < lines.length && attempted < LIMITS.batchCommands; i += 1) {
    if (runId && canceledRuns.has(runId)) {
      // The client sends no further chunk of a canceled run.
      canceledRuns.delete(runId);
      canceled = true;
      break;
    }
    const name = lines[i].trim();
    if (!name || !safeLabel(name)) {
      skipped += 1;
      continue;
    }
    attempted += 1;
    if (!dryRun) {
      logEvent({ kind: "ir", deviceId, command: name, runId });
      lastReply = "sim sent";
      // A short real wait per command so a sweep can be watched and stopped.
      await new Promise((resolve) => setTimeout(resolve, Math.min(delayMs, 250)));
    }
    sent += 1;
  }
  skipped += lines.length - i;
  if (sent === 0 && !canceled) {
    sendError(res, 400, "no valid commands selected");
    return;
  }
  sendJson(res, 200, {
    ok: true,
    deviceId,
    runId,
    dryRun,
    canceled,
    sent,
    skipped,
    attempted,
    failed: 0,
    delayMs,
    elapsedMs: Date.now() - started,
    lastReply
  });
}

function handleIrCancel(res, params) {
  const runId = String(params.runId ?? "");
  if (!/^[A-Za-z0-9_.-]{1,96}$/.test(runId)) {
    sendError(res, 400, "invalid IR run id");
    return;
  }
  canceledRuns.add(runId);
  // A cancel that came after its run finished is never collected: keep the newest.
  if (canceledRuns.size > MAX_CANCELED_RUNS) canceledRuns.delete(canceledRuns.values().next().value);
  sendJson(res, 200, { ok: true, runId, canceled: true });
}

function handleIrLabTarget(res) {
  const lab = ensureLabDevice();
  sendJson(res, lab.ok ? 200 : 500, {
    ok: lab.ok,
    deviceId: lab.ok ? lab.id : "",
    name: LAB_DEVICE_NAME,
    created: Boolean(lab.created),
    message: lab.msg
  });
}

function handleIrLabClear(res, params) {
  const lab = ensureLabDevice();
  if (!lab.ok) {
    sendError(res, 500, lab.msg);
    return;
  }
  const deviceId = String(params.deviceId ?? "") || lab.id;
  if (deviceId !== lab.id) {
    sendError(res, 400, "clear only supports the temporary sweep device");
    return;
  }
  const entry = findDeviceEntry(deviceId);
  if (!entry) {
    sendError(res, 500, `Device ${deviceId} not found.`);
    return;
  }
  const count = deviceCommands(entry).length;
  entry.Commands = [];
  sendJson(res, 200, { ok: true, deviceId, message: `Cleared ${count} commands from device ${deviceId}.` });
}

// build_irdb_nec_keycode(): IRDB's NEC, NEC1, NEC1-f16 and NEC2 rows, each
// byte bit-reversed; NEC2 repeats the whole frame.
function irdbKeycode(protocol, device, subdevice, fn) {
  const nec2 = /^nec2$/i.test(protocol);
  if (!nec2 && !/^(nec|nec1|nec1-f16)$/i.test(protocol)) return null;
  const d = parseInt(device, 10) || 0;
  const s = !subdevice || subdevice === "-1" ? d ^ 0xff : parseInt(subdevice, 10) || 0;
  const f = parseInt(fn, 10) || 0;
  // strtoul() wraps a negative value past 255, so the C refuses it too.
  if (![d, s, f].every((n) => n >= 0 && n <= 255)) return null;
  const rev = (n) => parseInt(n.toString(2).padStart(8, "0").split("").reverse().join(""), 2);
  const byte = (n) => rev(n).toString(16).toUpperCase().padStart(2, "0");
  const value = `0x${byte(d)}${byte(s)}${byte(f)}${byte(~f & 0xff)}`;
  return `G:Toshiba 32 Bit:(${value})(${nec2 ? value : "Repeat"})():3`;
}

// keycode_protocol_id(): the protocol a KeyCode names. Built-in hub protocols
// mirror BUILTIN_PROTOCOLS in payload/source/codex_webui.c.
const BUILTIN_SIM_PROTOCOLS = [
  { "Id-": 2, Id: 2, Name: "Toshiba 32 Bit" },
  { "Id-": 17, Id: 17, Name: "Sony 15 Bit" },
  { "Id-": 18, Id: 18, Name: "Sony 20 Bit" },
  { "Id-": 55, Id: 55, Name: "Cambridge 32 Bit Dual" },
  { "Id-": 202, Id: 202, Name: "Saitek 11 Bit" },
  { "Id-": 679, Id: 679, Name: "MemorexO1 32 Bit" },
  { "Id-": 686, Id: 686, Name: "Samsung 16 and 20 Bit" },
];

function keycodeProtocolId(code) {
  const name = /^G:([^:]+):/.exec(String(code || ""))?.[1];
  return BUILTIN_SIM_PROTOCOLS.find((p) => p.Name === name)?.["Id-"] ?? 0;
}

// bulk_import_irdb_commands(): name|keycode, name|keycode|code, name|raw|data, or IRDB CSV.
function handleIrdbImport(res, params) {
  const deviceId = String(params.deviceId ?? "");
  const entry = safeLabel(deviceId) ? findDeviceEntry(deviceId) : null;
  if (!entry) {
    sendError(res, 400, safeLabel(deviceId) ? "Failed to locate device command list." : "Invalid device for IRDB import.");
    return;
  }
  const remaining = LIMITS.storedCommands - deviceCommands(entry).length;
  if (remaining <= 0) {
    sendError(res, 400, `Device ${deviceId} already has the local storage limit of ${LIMITS.storedCommands} commands.`);
    return;
  }
  const staged = [];
  const taken = new Set(deviceCommands(entry).map((c) => String(c?.Name ?? "")));
  const firstId = nextCommandId();
  let submitted = 0;
  let skippedExisting = 0;
  let rejected = 0;
  for (const rawLine of String(params.payload ?? "").split("\n")) {
    const line = rawLine.trim();
    if (!line) continue;
    let name = "";
    let signal = null;
    if (line.includes("|")) {
      const f = line.split("|").map((v) => v.trim());
      name = f[0];
      if (f.length >= 3 && f[1].toLowerCase() === "raw") signal = { mode: "raw", raw: f[2] };
      else if (f.length >= 3 && f[1].toLowerCase() === "keycode") signal = { mode: "keycode", code: f[2] };
      else if (f.length >= 2) signal = { mode: "keycode", code: f[1] };
    } else {
      const f = line.split(",").map((v) => v.trim());
      if (f.length >= 5 && f[0].toLowerCase() !== "functionname") {
        name = f[0];
        signal = { mode: "keycode", code: irdbKeycode(f[1], f[2], f[3], f[4]) ?? "" };
      }
    }
    if (!name) continue;
    submitted += 1;
    if (!safeLabel(name)) {
      rejected += 1;
    } else if (taken.has(name)) {
      skippedExisting += 1;
    } else if (signal.mode === "raw"
      ? !signal.raw || signal.raw.length > 4096 || /[\u0000-\u001f\u007f]/.test(signal.raw)
      : !signal.code || !keycodeProtocolId(signal.code)) {
      rejected += 1;
    } else if (staged.length >= remaining) {
      rejected += 1;
    } else {
      staged.push(irCommand(firstId + staged.length, name, { protocolId: keycodeProtocolId(signal.code) || 2, ...signal }));
      taken.add(name);
    }
  }
  const counts = `Submitted: ${submitted}  Imported: ${staged.length}  Skipped existing: ${skippedExisting}  Rejected: ${rejected}`;
  if (!staged.length) {
    const message = !submitted ? "IRDB import payload was empty."
      : skippedExisting === submitted ? `All submitted names already exist. ${counts}`
      : !skippedExisting ? `Backend rejected malformed/raw commands. ${counts}`
      : `No supported new IRDB commands were selected. ${counts}`;
    sendError(res, 400, message);
    return;
  }
  deviceCommands(entry).push(...staged);
  logEvent({ kind: "ir-import", deviceId, imported: staged.length });
  sendJson(res, 200, { ok: true, message: counts });
}

// Catalog test surface only: no Logitech connection. The named protocols
// model what a fixture hub already has; additional validated protocols passed
// on /api/catalog-import are appended without replacing existing IDs.
const CATALOG_PROTOCOLS = [
  { "Id-": 2, Id: 2, Name: "Toshiba 32 Bit" },
  { "Id-": 17, Id: 17, Name: "Sony 15 Bit" },
  { "Id-": 18, Id: 18, Name: "Sony 20 Bit" },
];

function isValidSimProtocolRecord(record) {
  if (!record || typeof record !== "object" || Array.isArray(record)) return false;
  if (record.__type !== "IrProtocol") return false;
  const pid = record["Id-"];
  if (!Number.isInteger(pid) || pid <= 0 || pid > 999999) return false;
  const name = record.Name;
  if (typeof name !== "string" || !name || name.length > 127 || /[:\\"\u0000-\u001f\u007f]/.test(name)) return false;
  const freq = record.CarrierFrequency;
  if (typeof freq !== "number" || !Number.isFinite(freq) || freq < 10000 || freq > 500000) return false;
  if (!record.KeyCode || typeof record.KeyCode !== "object" || Array.isArray(record.KeyCode)) return false;
  if (!Array.isArray(record.IRSegments)) return false;
  if (record.CodeSegments !== undefined && record.CodeSegments !== null && !Array.isArray(record.CodeSegments)) return false;
  const hasIr = record.IRSegments.some((s) => s && typeof s === "object" && !Array.isArray(s));
  const hasCode = Array.isArray(record.CodeSegments) && record.CodeSegments.some((s) => s && typeof s === "object" && !Array.isArray(s));
  return hasIr || hasCode;
}

function handleCatalogImport(res, params) {
  const entry = findDeviceEntry(String(params.deviceId ?? ""));
  if (!entry || !Array.isArray(params.commands) || !params.commands.length || params.commands.length > LIMITS.batchCommands) {
    sendError(res, 400, "Catalog import needs a device and commands list within the request limit.");
    return;
  }
  const bundled = [];
  if (Array.isArray(params.protocols)) {
    const seenIds = new Set();
    const seenNames = new Set();
    for (const proto of params.protocols.slice(0, 32)) {
      if (!isValidSimProtocolRecord(proto)) continue;
      if (seenIds.has(proto["Id-"]) || seenNames.has(proto.Name)) continue;
      seenIds.add(proto["Id-"]);
      seenNames.add(proto.Name);
      bundled.push(proto);
    }
  }
  const staged = [];
  const usedBundled = new Set();
  const usedBuiltins = new Set();
  const taken = new Set(deviceCommands(entry).map((c) => c.Name));
  let rejected = 0;
  let skipped = 0;
  const missing = new Set();
  for (const row of params.commands) {
    if (!row || typeof row.name !== "string" || !safeLabel(row.name)) { rejected++; continue; }
    if (taken.has(row.name)) { skipped++; continue; }
    const raw = typeof row.raw === "string" ? row.raw : "";
    const code = typeof row.keycode === "string" ? row.keycode : "";
    const name = /^G:([^:]+):/.exec(code)?.[1];
    let protocolId = CATALOG_PROTOCOLS.find((p) => p.Name === name)?.["Id-"] ?? CATALOG_PROTOCOLS.find((p) => p.Name === name)?.Id;
    if (!protocolId && name) {
      const builtin = BUILTIN_SIM_PROTOCOLS.find((p) => p.Name === name);
      if (builtin) {
        protocolId = builtin["Id-"];
        usedBuiltins.add(builtin);
      }
    }
    if (!protocolId && name) {
      const extra = bundled.find((p) => p.Name === name);
      if (extra &&
          !CATALOG_PROTOCOLS.some((p) => (p["Id-"] ?? p.Id) === extra["Id-"]) &&
          !BUILTIN_SIM_PROTOCOLS.some((p) => p["Id-"] === extra["Id-"])) {
        protocolId = extra["Id-"];
        usedBundled.add(extra);
      }
    }
    if (!raw && name && !protocolId) { rejected++; missing.add(name); continue; }
    if ((raw ? raw.length > 2047 || /[\u0000-\u001f\u007f]/.test(raw) : !protocolId || code.length > 511) ||
        deviceCommands(entry).length + staged.length >= LIMITS.storedCommands) { rejected++; continue; }
    staged.push(irCommand(nextCommandId() + staged.length, row.name, { mode: raw ? "raw" : "keycode", raw, code, protocolId }));
    taken.add(row.name);
  }
  // Same wording as format_catalog_missing_protocol_result in codex_webui.c.
  const counts = `Submitted: ${params.commands.length}  Imported: ${staged.length}  Skipped existing: ${skipped}  Rejected: ${rejected}`;
  const names = [...missing].join(", ");
  const message = !missing.size ? counts
    : staged.length ? `${counts}. Not imported: commands for ${names}, an IR protocol this hub doesn't have.`
    : `This hub doesn't have the IR protocol ${names} that these commands need, so nothing was imported. ` +
      `Download the device from the Logitech catalog again with the current Melodious app; the protocol comes with it. ${counts}`;
  if (!staged.length) { sendError(res, 400, message); return; }
  for (const b of usedBuiltins) {
    if (!CATALOG_PROTOCOLS.some((p) => (p["Id-"] ?? p.Id) === b["Id-"])) CATALOG_PROTOCOLS.push(b);
  }
  for (const extra of usedBundled) {
    if (!CATALOG_PROTOCOLS.some((p) => (p["Id-"] ?? p.Id) === extra["Id-"])) CATALOG_PROTOCOLS.push(extra);
  }
  deviceCommands(entry).push(...staged);
  logEvent({ kind: "catalog-import", deviceId: String(params.deviceId), imported: staged.length });
  sendJson(res, 200, { ok: true, message });
}

/* The hub fetches remotecentral.com itself; the sim never goes online and
   answers like a hub without internet access. */
function handleRemoteCentralFetch(res, params) {
  const path = String(params.path ?? "").trim();
  if (!path.startsWith("/cgi-bin/codes/") || path.includes("..")) {
    sendJson(res, 400, { ok: false, source: "remotecentral", error: "invalid RemoteCentral path" });
    return;
  }
  sendJson(res, 200, { ok: false, source: "remotecentral", path, error: "SIMULATED HUB — no internet access" });
}

function buttonIdentity(button) {
  if (!button || typeof button !== "object") return "";
  if (button.ButtonKey != null && button.ButtonKey !== "") return String(button.ButtonKey);
  if (button.TextOnRemote != null && button.TextOnRemote !== "") return String(button.TextOnRemote);
  if (button.MenuItem && button.MenuItem.IndexInMenu != null) return String(button.MenuItem.IndexInMenu);
  return "";
}

function handleControlButton(res, params) {
  const activityId = String(params.activityId ?? "").trim();
  const buttonKey = String(params.buttonKey ?? "").trim();
  let pressType = String(params.pressType ?? "press").trim().toLowerCase() || "press";
  if (!/^-?\d+$/.test(activityId)) {
    sendError(res, 400, "activityId must be -1 or a non-negative integer");
    return;
  }
  if (!buttonKey) {
    sendError(res, 400, "buttonKey is required");
    return;
  }
  if (!["press", "long", "double"].includes(pressType)) pressType = "press";
  const buttonMaps = Array.isArray(state.mapList.ButtonMaps) ? state.mapList.ButtonMaps : [];
  const maps = buttonMaps.filter((map) =>
    map && map.__type === "ActivityButtonMap" && String(map["ActivityId-"]) === activityId);
  if (!maps.length) {
    sendError(res, 404, `no ActivityButtonMap for activityId ${activityId}`);
    return;
  }
  let button = null;
  for (const map of maps) {
    const buttons = Array.isArray(map.Buttons) ? map.Buttons : [];
    button = buttons.find((candidate) => buttonIdentity(candidate) === buttonKey) || null;
    if (button) break;
  }
  if (!button) {
    sendError(res, 404, `button "${buttonKey}" not found in activity ${activityId} maps`);
    return;
  }
  const actionFor = {
    press: button.ButtonAction,
    long: button.ButtonLongPressAction,
    double: button.ButtonDoublePressAction
  };
  const action = actionFor[pressType] || button.ButtonAction;
  if (!action || typeof action !== "object") {
    sendError(res, 404, `button "${buttonKey}" has no action for pressType "${pressType}"`);
    return;
  }
  if (action.__type !== "ButtonCommandAction" || action["DeviceId-"] == null || !action.CommandName) {
    sendError(res, 422, `button "${buttonKey}" action is not a device command (${action.__type || "unknown"})`);
    return;
  }
  const deviceId = String(action["DeviceId-"]);
  const command = String(action.CommandName);
  logEvent({ kind: "button", activityId, buttonKey, pressType, deviceId, command });
  sendJson(res, 200, { ok: true, deviceId, command, pressType, activityId });
}

const EXPORTS = {
  "/export/protocols": { file: "ProtocolList.json", resource: () => ({ Protocols: CATALOG_PROTOCOLS }) },
  "/export/activities": { file: "ActivityList.json", resource: () => state.activityList },
  "/export/maps": { file: "MapList.json", resource: () => state.mapList },
  "/export/functions": { file: "FunctionList.json", resource: () => state.functionList },
  "/export/devices": { file: "DeviceList.json", resource: () => state.deviceList },
  "/export/automation": { file: "AutomationConfig.json", resource: () => ({}) },
  "/export/mqtt": { file: "mqtt.json", resource: () => ({}) },
  "/export/wifi": { file: "wifi.json", resource: () => ({}) },
  "/export/restrictions": { file: "activity-restrictions.json", resource: () => ({ version: 1, activities: simRestrictions }) }
};

function handleExport(res, pathname) {
  if (pathname === "/export/cloud") {
    const body = "1\n";
    res.writeHead(200, {
      "Content-Type": "text/plain; charset=utf-8",
      "Content-Length": Buffer.byteLength(body),
      "Cache-Control": "no-store"
    });
    res.end(body);
    return;
  }
  if (pathname === "/export/timezone") {
    const body = "America/New_York\nEST5EDT,M3.2.0,M11.1.0\n";
    res.writeHead(200, {
      "Content-Type": "text/plain; charset=utf-8",
      "Content-Length": Buffer.byteLength(body),
      "Cache-Control": "no-store"
    });
    res.end(body);
    return;
  }
  if (pathname === "/export/ntp") {
    // No custom NTP server set: the hub uses the default public ones.
    res.writeHead(200, {
      "Content-Type": "text/plain; charset=utf-8",
      "Content-Length": 0,
      "Cache-Control": "no-store"
    });
    res.end("");
    return;
  }
  if (pathname === "/export/bundle") {
    // The hub's v3 shape (codex_webui's send_bundle_download): every member
    // a string under "files", so the web app's restore summary and the
    // hub's own restore read the same members. The lists and the
    // restrictions are what the single exports give; the settings the
    // simulator keeps no state for are fixed stand-ins.
    const text = (value) => JSON.stringify(value);
    sendJson(res, 200, {
      format: "harmony-owner-bundle-v3",
      formatVersion: 3,
      source: { hubId: SIM_HUB_ID },
      // The sim's sign-in is off, so like the hub it omits the account files.
      accountFiles: "omitted-signin-off",
      simulated: true,
      files: {
        "DeviceList.json": text(state.deviceList),
        "FunctionList.json": text(state.functionList),
        "ProtocolList.json": text({ Protocols: CATALOG_PROTOCOLS }),
        "ActivityList.json": text(state.activityList),
        "MapList.json": text(state.mapList),
        "AutomationConfig.json": "{}",
        "mqtt-config.json": text({ enabled: false, broker: { host: "", password: "" }, baseTopic: "harmony/hub" }),
        "wpa_supplicant.conf": 'network={\n  ssid="simulated"\n  psk="simulated"\n}\n',
        "bt-devices.json": text({ version: 1, devices: [] }),
        "activity-restrictions.json": text({ version: 1, activities: simRestrictions }),
        "cloud-blocker.conf": "1\n",
        "timezone.conf": "America/New_York\nEST5EDT,M3.2.0,M11.1.0\n",
        "multi_remote.conf": simMultiEnabled ? "1\n" : "0\n",
        // Same-hub-only settings, as on a hub: clearly fake stand-ins (the
        // simulator keeps no such state, and no member is ever empty).
        "bthid_target": "type=btkeyboard\nbdaddr=02:00:00:00:00:01\n",
        "bthid_profile": "type=btkeyboard\n",
        "usb_eth.conf": "ENABLED=0\nWIFI_OFF=0\nIP_MODE=dhcp\n",
        "androidtv/tvs.tsv": "androidtv00000000\t192.0.2.10\t-\t-\tsimulated TV\n",
        "androidtv/client.key.der": Buffer.from("simulated client key (not a real key)").toString("base64"),
        "webos/tvs.tsv": "webos00000000\t192.0.2.11\t-\tsimulated\tsimulated TV\t-\n"
      }
    }, { "Content-Disposition": 'attachment; filename="harmony-owner-bundle.json"' });
    return;
  }
  const entry = EXPORTS[pathname];
  if (!entry) {
    sendError(res, 404, "not found");
    return;
  }
  sendJson(res, 200, entry.resource(), {
    "Content-Disposition": `attachment; filename="${entry.file}"`
  });
}

/* Like codex_webui's request_same_origin_json(): the routes that change the
   radio, pair or forget a TV, replace a device set or reboot the hub take
   only application/json, and a browser's Origin, when sent, must be this
   host. */
const SAME_ORIGIN_JSON_ROUTES = new Set([
  "POST /api/import",
  "POST /api/multi-remote", "POST /api/remote-model", "POST /api/remote-unpair", "POST /api/remotes/diagnostics", "POST /api/remote-background", "POST /api/usb-eth", "POST /api/night-mode", "POST /api/usb-wifi",
  "POST /api/remote-images", "POST /api/activity-icon", "POST /api/favorites",
  "POST /api/activity-restrictions",
  // Pairing and the network TV and Switch 2 device sets.
  "POST /api/androidtv/pair-start", "POST /api/androidtv/pair-finish", "POST /api/androidtv/pair-cancel",
  "POST /api/androidtv/forget", "POST /api/androidtv/rename", "POST /api/androidtv/devices",
  "POST /api/firetv/pair-start", "POST /api/firetv/pair-cancel",
  "POST /api/firetv/forget", "POST /api/firetv/rename", "POST /api/firetv/devices",
  "POST /api/sonos/pair-start", "POST /api/sonos/pair-cancel",
  "POST /api/sonos/refresh", "POST /api/sonos/forget", "POST /api/sonos/rename", "POST /api/sonos/devices",
  "POST /api/enigma2/pair-start", "POST /api/enigma2/pair-cancel",
  "POST /api/enigma2/forget", "POST /api/enigma2/rename", "POST /api/enigma2/devices",
  "POST /api/denon/pair-start", "POST /api/denon/pair-cancel",
  "POST /api/denon/refresh", "POST /api/denon/forget", "POST /api/denon/rename",
  "POST /api/denon/devices", "POST /api/denon/heos-devices",
  "POST /api/xbox/pair-start", "POST /api/xbox/pair-cancel",
  "POST /api/xbox/forget", "POST /api/xbox/rename", "POST /api/xbox/devices",
  "POST /api/sony/pair-start", "POST /api/sony/pair-cancel",
  "POST /api/sony/refresh", "POST /api/sony/forget", "POST /api/sony/rename", "POST /api/sony/devices",
  "POST /api/switch2/devices", "POST /api/wol/devices", "POST /api/pairing/start", "POST /api/pairing/finish", "POST /api/pairing/cancel",
  // Checked by the hub already: Android TV inputs, and the webOS changes
  // (webos/cmd and switch2/cmd also take loopback, so the sim leaves them).
  "POST /api/androidtv/inputs", "POST /api/androidtv/try",
  "POST /api/webos/devices", "POST /api/webos/save", "POST /api/webos/pair-start", "POST /api/webos/pair-cancel",
  "POST /api/webos/refresh", "POST /api/webos/forget",
  "POST /api/roku/devices", "POST /api/roku/pair-start", "POST /api/roku/pair-cancel",
  "POST /api/roku/refresh", "POST /api/roku/forget", "POST /api/roku/rename",
  // Home-control devices added in the Logitech app.
  "POST /api/home-control/remove", "POST /api/home-control/restore",
  // Generic plugin device setup and pairing.
  "POST /api/plugins/v1/devices", "POST /api/plugins/v1/pair",
  "POST /api/plugins/v1/rollback", "POST /api/plugins/v1/remove",
]);
const SAME_ORIGIN_JSON_ERROR =
  "This change takes a JSON request (Content-Type: application/json) from the hub's own web app.";

function sameOriginJson(req) {
  const type = String(req.headers["content-type"] || "");
  const m = /^application\/json(?:$|[;\s])/i.exec(type.trim());
  if (!m) return false;
  if (req.headers.origin === undefined) return true;
  const o = /^https?:\/\/(.*)$/i.exec(String(req.headers.origin).trim());
  const host = String(req.headers.host || "").trim();
  return Boolean(o && host && o[1].toLowerCase() === host.toLowerCase());
}

// POST /import (a form route, not under /api/). The sim stores nothing; like
// codex_webui's handle_import it rejects an unknown target, then checks the
// payload's shape (backup-model.js mirrors validate_import_payload), and only
// then refuses a bundle or resource list with 503 while the hub is not ready,
// unless the form asks to restore anyway (force=1). Answers in the hub's
// form-page shape (<div class='msg'>).
function handleImportForm(res, params) {
  const target = String(params.target || "");
  const payload = String(params.payload || "");
  let status = 200;
  let msg;
  if (!Object.hasOwn(IMPORT_LABELS, target)) {
    msg = "Unknown import target.";
  } else {
    const shape = validateImportPayload(target, payload);
    const notReady = SIM_READY_TARGETS.has(target) && !simConfigReady.ready;
    if (!shape.ok) {
      msg = shape.message;
    } else if (notReady && params.force !== "1") {
      status = 503;
      msg = simConfigReady.message;
    } else {
      msg = `Imported ${IMPORT_LABELS[target]} (simulated: nothing was written).` +
        (notReady ? " The hub was not ready yet: reboot it and check that its devices respond." : "");
    }
  }
  const escaped = msg.replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
  res.writeHead(status, { "Content-Type": "text/html; charset=utf-8", "Cache-Control": "no-store" });
  res.end(`<!doctype html><html><body><div class='msg'>${escaped}</div></body></html>`);
}

/* The simulated hub's id, as GET /api/version reports it and a bundle's
   source.hubId is compared with. */
const SIM_HUB_ID = "20263244";

/* POST /api/import: the backup as the raw JSON body. Like the hub, it checks
   the shape and readiness, then answers what it restored and skipped; like
   handleImportForm, it writes nothing. */
function handleImportRaw(res, params) {
  const target = String(params.target || "bundle");
  const raw = String(params.__raw ?? "").trim();
  if (!rawImportTarget(target)) {
    sendJson(res, 400, { ok: false, error: "Unknown or unsupported import target. Wi-Fi and the cloud blocker go through /import." });
    return;
  }
  if (!raw) {
    sendJson(res, 400, { ok: false, error: "The request has no backup in its body." });
    return;
  }
  if (Buffer.byteLength(raw) > MAX_IMPORT_BODY) {
    sendJson(res, 413, { ok: false, error: "request body is too large for this hub" });
    return;
  }
  const shape = validateImportPayload(target, raw);
  if (!shape.ok) {
    sendJson(res, 400, { ok: false, error: shape.message });
    return;
  }
  const notReady = SIM_READY_TARGETS.has(target) && !simConfigReady.ready;
  if (notReady && params.force !== "1") {
    sendJson(res, 503, { ok: false, error: simConfigReady.message });
    return;
  }
  let restored = [IMPORT_LABELS[target]];
  let skipped = [];
  let source = "unknown";
  if (target === "bundle") {
    const plan = describeRestore(raw, SIM_HUB_ID, { accounts: params.accounts === "1", devicesOnly: params.only === "devices" });
    if (plan) {
      source = plan.relation;
      restored = plan.restore;
      skipped = plan.skip;
    }
  }
  sendJson(res, 200, {
    ok: true,
    message: `Imported ${IMPORT_LABELS[target]} (simulated: nothing was written).`,
    target,
    source,
    forced: notReady,
    rebootRecommended: false,
    restored,
    skipped,
  });
}

async function handleApi(req, res, pathname, url) {
  if (req.method === "POST" && pathname === "/api/ha-state") {
    await handleHaStatePost(req, res);
    return;
  }
  let params;
  try {
    params = await parseParams(req, url);
  } catch (error) {
    sendError(res, error.status || 413, error.message || "bad request body");
    return;
  }
  const route = `${req.method} ${pathname}`;
  if (SAME_ORIGIN_JSON_ROUTES.has(route) && !sameOriginJson(req)) {
    sendJson(res, 403, { ok: false, error: SAME_ORIGIN_JSON_ERROR });
    return;
  }
  if (handlePluginApi(req, res, route, params)) return;
  switch (route) {
    case "POST /api/import":
      handleImportRaw(res, params);
      return;
    case "GET /api/activity-config":
      handleActivityConfig(res);
      return;
    case "GET /api/activity-state":
      handleActivityState(res);
      return;
    case "POST /api/activity-run":
      handleActivityRun(res, params);
      return;
    case "POST /api/activity-save":
      if (simSaveFault(res, params)) return;
      handleActivitySave(res, params);
      return;
    case "POST /api/activity-sync":
      handleActivitySync(res);
      return;
    case "POST /api/device-settings":
      handleDeviceSettings(res, params);
      return;
    case "GET /api/device-state":
      handleDeviceStateGet(res);
      return;
    case "POST /api/device-state":
      handleDeviceStateSet(res, params);
      return;
    case "GET /api/ha-state":
      handleHaStateGet(res, params);
      return;
    case "POST /api/device-screen":
      // The hub builds Touch screens in codexactivity.lua; a copy here could drift.
      sendJson(res, 501, { ok: false, error: "The simulator doesn't build Touch screens; the hub does." });
      return;
    case "GET /api/inventory":
      handleInventory(res);
      return;
    case "GET /api/device-commands":
    case "POST /api/device-commands":
      handleDeviceCommands(res, params);
      return;
    case "POST /api/ir-send":
      handleIrSend(res, params);
      return;
    case "POST /api/control-button":
    case "GET /api/control-button":
      handleControlButton(res, params);
      return;
    case "GET /api/sim/events":
      sendJson(res, 200, { ok: true, events: state.events.slice(-EVENT_LOG_LIMIT) });
      return;
    case "POST /api/sim/reset": {
      try {
        loadFixture(typeof params.fixture === "string" && params.fixture ? params.fixture : undefined);
        resetSimRemotes();
        resetSimBackground();
        simSaveFaults = [];
        simImages.clear();
        simIconNext = 1;
        resetSimFavorites();
        state.events.length = 0;
        simConfigReady = { ...SIM_CONFIG_READY };
        captureArmed = false;
        canceledRuns.clear();
        simSendFailures.clear();
        simPairingMarkers.clear();
        simCookies.clear();
        simTrackedInputs.clear();
        resetPluginSim();
        sendJson(res, 200, { ok: true, revision: state.revision, currentActivityId: state.currentActivityId });
      } catch (error) {
        sendError(res, 500, `fixture reload failed: ${error.message}`);
      }
      return;
    }
    case "GET /api/androidtv/status":
      sendJson(res, 200, {
        ok: true, version: "sim", identity: "ready",
        tvs: [...simAndroidTv.tvs.values()].map((tv) => ({
          id: tv.id, name: tv.name, vendor: tv.asleep ? "" : process.env.SIM_ANDROIDTV_VENDOR || "Sim", model: tv.asleep ? "" : "Sim TV",
          host: tv.host, mac: "02:00:00:00:00:60", connected: !tv.asleep,
          on: tv.on, volume: 12, volume_max: 100, muted: false, keys_sent: 0, connects: 1, app_links: true,
          inputs: parseProfile(simAndroidTv.profiles.get(tv.id) ?? "")?.method ?? "builtin", error: ""
        }))
      });
      return;
    case "GET /api/androidtv/discover":
      sendJson(res, 200, {
        ok: true, searching: false,
        found: SIM_ANDROIDTV_FOUND.map((f) => ({
          ...f, paired: [...simAndroidTv.tvs.values()].find((tv) => tv.host === f.host)?.id ?? ""
        }))
      });
      return;
    case "POST /api/androidtv/pair-start": {
      const host = String(params.host ?? "");
      if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(host)) {
        sendJson(res, 200, { ok: false, error: "Enter the TV's IPv4 address, such as 192.168.1.40." });
        return;
      }
      simAndroidTv.pair = { state: "preparing", host, name: String(params.name ?? ""), error: "", tvId: "", at: Date.now() };
      sendJson(res, 200, simAndroidTvPairState());
      return;
    }
    case "GET /api/androidtv/pair-status":
      sendJson(res, 200, simAndroidTvPairState());
      return;
    case "POST /api/androidtv/pair-finish": {
      const code = String(params.code ?? "").toUpperCase();
      if (simAndroidTvPairState().state !== "code") {
        sendJson(res, 200, { ok: false, error: "The TV isn't waiting for a code. Start again." });
        return;
      }
      if (code !== SIM_ANDROIDTV_CODE) {
        sendJson(res, 200, { ok: false, error: "That code doesn't match. Check the code on the TV and try again." });
        return;
      }
      simAndroidTv.pair.state = "checking";
      simAndroidTv.pair.at = Date.now();
      sendJson(res, 200, simAndroidTvPairState());
      return;
    }
    case "POST /api/androidtv/pair-cancel": {
      // Like codex_androidtv: a pairing that has finished stays, and the answer
      // names its TV so the caller can tidy up.
      const done = simAndroidTvPairState();
      simAndroidTv.pair.state = "idle";
      sendJson(res, 200, { ...done, state: "idle" });
      return;
    }
    case "GET /api/androidtv/inputs": {
      const id = String(params.device ?? "");
      if (!simAndroidTv.tvs.has(id)) {
        sendJson(res, 200, { ok: false, error: "No such TV." });
        return;
      }
      sendJson(res, 200, { ok: true, device: id, profile: simAndroidTv.profiles.get(id) ?? null });
      return;
    }
    case "POST /api/androidtv/inputs": {
      const id = String(params.device ?? "");
      if (typeof params.profile !== "string") {
        sendError(res, 400, "profile (the input settings as text, or \"\" for the built-in behaviour) is required");
        return;
      }
      const text = params.profile;
      if (!simAndroidTv.tvs.has(id)) {
        sendJson(res, 200, { ok: false, error: "No such TV." });
        return;
      }
      if (!text) simAndroidTv.profiles.delete(id);
      else if (!parseProfile(text)) {
        sendJson(res, 200, { ok: false, error: "not a profile codex_androidtv takes" });
        return;
      } else simAndroidTv.profiles.set(id, text);
      logEvent({ type: "androidtv-inputs", device: id, profile: text });
      sendJson(res, 200, { ok: true });
      return;
    }
    case "POST /api/androidtv/try": {
      const tv = simAndroidTv.tvs.get(String(params.device ?? ""));
      if (!tv) {
        sendJson(res, 200, { ok: false, error: "No such TV." });
        return;
      }
      if (params.method === "power") {
        if (tv.asleep) {
          // Wake-on-LAN: the TV takes a few seconds to join the network.
          setTimeout(() => { tv.asleep = false; tv.on = true; }, 3000);
        } else {
          tv.on = true;
        }
      } else if (tv.asleep) {
        sendJson(res, 200, { ok: false, error: "The TV isn't connected." });
        return;
      } else if (!tv.on) {
        sendJson(res, 200, { ok: false, error: "The TV is off. Turn it on first." });
        return;
      }
      logEvent({ type: "androidtv-try", ...params });
      sendJson(res, 200, { ok: true });
      return;
    }
    case "GET /api/androidtv/input-presets": {
      try {
        sendJson(res, 200, JSON.parse(fs.readFileSync(SIM_ANDROIDTV_PRESETS, "utf8")));
      } catch (error) {
        sendJson(res, 200, { ok: false, error: `no presets file (${error.message})` });
      }
      return;
    }
    case "POST /api/androidtv/forget":
      simAndroidTv.profiles.delete(String(params.id ?? ""));
      simAndroidTv.tvs.delete(String(params.id ?? ""));
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/androidtv/rename":
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/androidtv/devices":
      handleAndroidTvDevices(res, params);
      return;
    case "GET /api/firetv/status":
      sendJson(res, 200, {
        ok: true, version: "1.0.0", identity: "ready",
        tvs: [...simFireTv.tvs.values()].map((tv) => ({
          id: tv.id, name: tv.name, host: tv.host, mac: "", connected: true,
          on: tv.on, power: tv.on ? "on" : "standby", paired: true, keys_sent: 0, connects: 1, error: ""
        }))
      });
      return;
    case "GET /api/firetv/discover":
      sendJson(res, 200, {
        ok: true, searching: false,
        found: [...simFireTv.tvs.values()].map((tv) => ({ name: tv.name, host: tv.host, paired: tv.id }))
      });
      return;
    case "POST /api/firetv/pair-start": {
      const host = String(params.host ?? "");
      if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(host)) {
        sendJson(res, 200, { ok: false, error: "Enter the Fire TV's IPv4 address, such as 192.168.1.40." });
        return;
      }
      simFireTv.pair = { state: "preparing", host, name: String(params.name ?? ""), error: "", tvId: "", at: Date.now() };
      sendJson(res, 200, simFireTvPairState());
      return;
    }
    case "GET /api/firetv/pair-status":
      sendJson(res, 200, simFireTvPairState());
      return;
    case "POST /api/firetv/pair-cancel": {
      const done = simFireTvPairState();
      simFireTv.pair.state = "idle";
      sendJson(res, 200, { ...done, state: "idle" });
      return;
    }
    case "POST /api/firetv/forget":
      simFireTv.tvs.delete(String(params.id ?? ""));
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/firetv/rename": {
      const tv = simFireTv.tvs.get(String(params.id ?? ""));
      if (tv && params.name) tv.name = String(params.name);
      sendJson(res, 200, { ok: true });
      return;
    }
    case "POST /api/firetv/devices":
      handleFireTvDevices(res, params);
      return;
    case "GET /api/sonos/status":
      sendJson(res, 200, {
        ok: true, version: "1.0.0",
        sonos: [...simSonos.speakers.values()].map(simSonosPublicSpeaker)
      });
      return;
    case "GET /api/sonos/discover":
      sendJson(res, 200, {
        ok: true, searching: false,
        found: [...simSonos.speakers.values()].map((sp) => ({ name: sp.name, host: sp.host, uid: "RINCON_000E5873A1B21400", paired: sp.id }))
      });
      return;
    case "POST /api/sonos/pair-start": {
      const host = String(params.host ?? "");
      if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(host)) {
        sendJson(res, 200, { ok: false, error: "Enter the speaker's IPv4 address, such as 192.168.1.40." });
        return;
      }
      simSonos.pair = { state: "connecting", host, name: String(params.name ?? ""), error: "", tvId: "", at: Date.now() };
      sendJson(res, 200, simSonosPairState());
      return;
    }
    case "GET /api/sonos/pair-status":
      sendJson(res, 200, simSonosPairState());
      return;
    case "POST /api/sonos/pair-cancel": {
      const done = simSonosPairState();
      simSonos.pair.state = "idle";
      sendJson(res, 200, { ...done, state: "idle" });
      return;
    }
    case "POST /api/sonos/refresh": {
      const sp = simSonos.speakers.get(String(params.id ?? ""));
      if (!sp) {
        sendJson(res, 200, { ok: false, error: "No such speaker." });
        return;
      }
      sendJson(res, 200, { ok: true, sonos: simSonosPublicSpeaker(sp) });
      return;
    }
    case "POST /api/sonos/forget":
      simSonos.speakers.delete(String(params.id ?? ""));
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/sonos/rename": {
      const sp = simSonos.speakers.get(String(params.id ?? ""));
      if (sp && params.name) sp.name = String(params.name);
      sendJson(res, 200, { ok: true });
      return;
    }
    case "POST /api/sonos/devices":
      handleSonosDevices(res, params);
      return;
    case "GET /api/enigma2/status":
      sendJson(res, 200, {
        ok: true, version: "1.0.0",
        boxes: [...simEnigma2.tvs.values()].map((b) => ({
          id: b.id, name: b.name, host: b.host, port: b.port, https: Boolean(b.https),
          connected: true, reachable: true, on: b.on, power: b.on ? "on" : "standby",
          paired: true, keys_sent: 0, connects: 1, error: ""
        }))
      });
      return;
    case "GET /api/enigma2/discover":
      sendJson(res, 200, {
        ok: true, searching: false,
        found: [...simEnigma2.tvs.values()].map((b) => ({ name: b.name, host: b.host, paired: b.id }))
      });
      return;
    case "POST /api/enigma2/pair-start": {
      const host = String(params.host ?? "").trim().toLowerCase();
      if (!/^[a-z0-9]([a-z0-9._-]*[a-z0-9])?$/.test(host)) {
        sendJson(res, 200, { ok: false, error: "Enter the receiver's address or hostname, such as 192.168.1.40 or dreambox.lan." });
        return;
      }
      const port = Number(params.port) > 0 ? Number(params.port) : (params.https ? 443 : 80);
      simEnigma2.pair = { state: "connecting", host, port, https: Boolean(params.https),
                          name: String(params.name ?? ""), error: "", boxId: "", at: Date.now() };
      sendJson(res, 200, simEnigma2PairState());
      return;
    }
    case "GET /api/enigma2/pair-status":
      sendJson(res, 200, simEnigma2PairState());
      return;
    case "POST /api/enigma2/pair-cancel": {
      const done = simEnigma2PairState();
      simEnigma2.pair.state = "idle";
      sendJson(res, 200, { ...done, state: "idle" });
      return;
    }
    case "POST /api/enigma2/forget":
      simEnigma2.tvs.delete(String(params.id ?? ""));
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/enigma2/rename": {
      const b = simEnigma2.tvs.get(String(params.id ?? ""));
      if (b && params.name) b.name = String(params.name);
      sendJson(res, 200, { ok: true });
      return;
    }
    case "POST /api/enigma2/devices":
      handleEnigma2Devices(res, params);
      return;
    case "GET /api/denon/status":
      sendJson(res, 200, {
        ok: true, version: "1.0.0",
        devices: [...simDenon.devices.values()]
      });
      return;
    case "GET /api/denon/discover":
      sendJson(res, 200, {
        ok: true, searching: false,
        found: [
          ...[...simDenon.devices.values()].filter((d) => d.typeId === "avr").map((d) => ({ id: `cand-${d.id}`, typeId: "avr", name: d.name, host: d.host, model: d.model, pid: "", paired: d.id })),
          ...[...simDenon.devices.values()].filter((d) => d.typeId === "heos").map((d) => ({ id: `cand-${d.id}`, typeId: "heos", name: d.name, host: d.host, model: d.model, pid: d.pid, paired: d.id })),
          { id: "cand-sim-avr", typeId: "avr", name: "AVR-X3800H", host: "192.168.1.50", model: "", pid: "", paired: "" },
          { id: "cand-sim-heos", typeId: "heos", name: "Living Room", host: "192.168.1.51", model: "HEOS 7", pid: "123456789", paired: "" }
        ]
      });
      return;
    case "GET /api/denon/discover-status":
      sendJson(res, 200, { ok: true, searching: false, found: [] });
      return;
    case "POST /api/denon/pair-start": {
      const host = String(params.host ?? "");
      if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(host)) {
        sendJson(res, 200, { ok: false, state: "failed", error: "Enter the device's IPv4 address, such as 192.168.1.40." });
        return;
      }
      simDenon.pair = {
        state: "preparing", host, name: String(params.name ?? ""),
        typeId: params.typeId === "heos" ? "heos" : "avr",
        pid: String(params.pid ?? ""), error: "", deviceId: "", at: Date.now()
      };
      sendJson(res, 200, simDenonPairState());
      return;
    }
    case "GET /api/denon/pair-status":
      sendJson(res, 200, simDenonPairState());
      return;
    case "POST /api/denon/pair-cancel": {
      const done = simDenonPairState();
      simDenon.pair.state = "idle";
      sendJson(res, 200, { ...done, state: "idle" });
      return;
    }
    case "POST /api/denon/refresh": {
      const dev = simDenon.devices.get(String(params.id ?? ""));
      sendJson(res, 200, dev ? { ok: true, device: dev } : { ok: false, error: "No such device." });
      return;
    }
    case "POST /api/denon/forget":
      simDenon.devices.delete(String(params.id ?? ""));
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/denon/rename": {
      const dev = simDenon.devices.get(String(params.id ?? ""));
      if (dev && params.name) dev.name = String(params.name);
      sendJson(res, 200, { ok: true });
      return;
    }
    case "POST /api/denon/devices":
      handleDenonDevices(res, params, "avr");
      return;
    case "POST /api/denon/heos-devices":
      handleDenonDevices(res, params, "heos");
    case "GET /api/xbox/status":
      sendJson(res, 200, {
        ok: true, version: "1.0.0", identity: "ready",
        consoles: [...simXbox.consoles.values()].map((c) => ({
          id: c.id, name: c.name, host: c.host, liveId: "",
          connected: true, on: c.on, power: c.on ? "on" : "standby",
          paired: true, sends: 0, keys_sent: 0, error: ""
        }))
      });
      return;
    case "GET /api/xbox/discover":
      sendJson(res, 200, {
        ok: true, searching: false,
        found: [...simXbox.consoles.values()].map((c) => ({ name: c.name, host: c.host, liveId: "", paired: c.id }))
      });
      return;
    case "POST /api/xbox/pair-start": {
      const host = String(params.host ?? "");
      if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(host)) {
        sendJson(res, 200, { ok: false, error: "Enter the Xbox's IPv4 address, such as 192.168.1.40." });
        return;
      }
      simXbox.pair = { state: "connecting", host, name: String(params.name ?? ""), error: "", consoleId: "", at: Date.now() };
      sendJson(res, 200, simXboxPairState());
      return;
    }
    case "GET /api/xbox/pair-status":
      sendJson(res, 200, simXboxPairState());
      return;
    case "POST /api/xbox/pair-cancel": {
      const done = simXboxPairState();
      simXbox.pair.state = "idle";
      sendJson(res, 200, { ...done, state: "idle" });
      return;
    }
    case "POST /api/xbox/forget":
      simXbox.consoles.delete(String(params.id ?? ""));
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/xbox/rename": {
      const c = simXbox.consoles.get(String(params.id ?? ""));
      if (c && params.name) c.name = String(params.name);
      sendJson(res, 200, { ok: true });
      return;
    }
    case "POST /api/xbox/devices":
      handleXboxDevices(res, params);
      return;
    case "GET /api/sony/status":
      sendJson(res, 200, {
        ok: true, version: "1.0.0",
        tvs: [...simSony.tvs.values()]
      });
      return;
    case "GET /api/sony/discover":
      sendJson(res, 200, {
        ok: true, searching: false,
        found: [...simSony.tvs.values()].map((tv) => ({ name: tv.name, host: tv.host, paired: tv.id }))
      });
      return;
    case "POST /api/sony/pair-start": {
      const host = String(params.host ?? "");
      if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(host)) {
        sendJson(res, 200, { ok: false, error: "Enter the TV's IPv4 address, such as 192.168.1.40." });
        return;
      }
      if (!String(params.psk ?? "").trim()) {
        sendJson(res, 200, { ok: false, error: "Enter the TV's pre-shared key, the one you set on the TV under Network > IP control authentication." });
        return;
      }
      simSony.pair = { state: "connecting", host, name: String(params.name ?? ""), mac: String(params.mac ?? ""), error: "", tvId: "", at: Date.now() };
      sendJson(res, 200, simSonyPairState());
      return;
    }
    case "GET /api/sony/pair-status":
      sendJson(res, 200, simSonyPairState());
      return;
    case "POST /api/sony/pair-cancel": {
      const done = simSonyPairState();
      simSony.pair.state = "idle";
      sendJson(res, 200, { ...done, state: "idle" });
      return;
    }
    case "POST /api/sony/refresh": {
      const tv = simSony.tvs.get(String(params.id ?? ""));
      if (!tv) {
        sendJson(res, 200, { ok: false, error: "No such Sony TV device." });
        return;
      }
      sendJson(res, 200, { ok: true, sony: tv });
      return;
    }
    case "POST /api/sony/forget":
      simSony.tvs.delete(String(params.id ?? ""));
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/sony/rename": {
      const tv = simSony.tvs.get(String(params.id ?? ""));
      if (tv && params.name) tv.name = String(params.name);
      sendJson(res, 200, { ok: true });
      return;
    }
    case "POST /api/sony/devices":
      handleSonyDevices(res, params);
      return;
    case "POST /api/switch2/devices":
      handleSwitch2Devices(res, params);
      return;
    case "POST /api/switch2/cmd":
      handleSwitch2Cmd(res, params);
      return;
    case "POST /api/wol/devices":
      handleWolDevices(res, params);
      return;
    case "POST /api/wol/cmd":
      handleWolCmd(res, params);
      return;
    case "POST /api/webos/devices":
      handleWebOsDevices(res, params);
      return;
    case "GET /api/home-control/devices":
      sendJson(res, 200, { ok: true, localOnly: true, devices: simHomeControl.map(simHomeControlPublic) });
      return;
    case "POST /api/home-control/remove":
      handleHomeControlRemove(res, params);
      return;
    case "POST /api/home-control/restore":
      handleHomeControlRestore(res, params);
      return;
    case "GET /api/webos/status":
      sendJson(res, 200, { ok: true, version: "1.0.0", tvs: [...simWebOs.tvs.values()].map(simWebOsPublicTv) });
      return;
    case "POST /api/webos/save":
      handleWebOsSave(res, params);
      return;
    case "POST /api/webos/pair-start":
      handleWebOsPairStart(res, params);
      return;
    case "GET /api/webos/pair-status":
      sendJson(res, 200, { ok: true, ...simWebOs.pair });
      return;
    case "POST /api/webos/pair-cancel":
      simWebOs.pair = { state: "idle", tvId: "", host: "", name: "", paired: false, error: "" };
      sendJson(res, 200, { ok: true, ...simWebOs.pair });
      return;
    case "POST /api/webos/refresh":
      handleWebOsRefresh(res, params);
      return;
    case "POST /api/webos/forget":
      simWebOs.tvs.delete(String(params.id ?? ""));
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/webos/cmd":
      handleWebOsCmd(res, params);
      return;
    case "POST /api/roku/devices":
      handleRokuDevices(res, params);
      return;
    case "GET /api/roku/status":
      sendJson(res, 200, { ok: true, version: "1.0.0", roks: [...simRoku.roks.values()].map(simRokuPublic) });
      return;
    case "GET /api/roku/discover": {
      const pairedFor = (host) => [...simRoku.roks.values()].find((t) => t.host === host)?.id || "";
      sendJson(res, 200, {
        ok: true, searching: false,
        found: [
          { name: "Roku …7973", host: "192.168.1.40", serial: "1GU48T017973", paired: pairedFor("192.168.1.40") },
          { name: "Roku TV (TCL)", host: "192.168.1.41", serial: "P0A070000007", paired: pairedFor("192.168.1.41") },
        ],
      });
      return;
    }
    case "POST /api/roku/pair-start":
      handleRokuPairStart(res, params);
      return;
    case "GET /api/roku/pair-status":
      sendJson(res, 200, { ok: true, ...simRoku.pair });
      return;
    case "POST /api/roku/pair-cancel":
      simRoku.pair = { state: "idle", tvId: "", host: "", name: "", paired: false, error: "" };
      sendJson(res, 200, { ok: true, ...simRoku.pair });
      return;
    case "POST /api/roku/refresh":
      handleRokuRefresh(res, params);
      return;
    case "POST /api/roku/forget":
      simRoku.roks.delete(String(params.id ?? ""));
      sendJson(res, 200, { ok: true });
      return;
    case "POST /api/roku/rename": {
      const rk = simRoku.roks.get(String(params.id ?? ""));
      if (rk && params.name) rk.name = String(params.name);
      sendJson(res, 200, { ok: true });
      return;
    }
    case "GET /api/remotes":
      sendJson(res, 200, simPairing
        ? { ok: true, pairing: true }
        : { ok: true, pairing: false, multiRemote: simMultiRemote, slots: SIM_RF_SLOTS, modelOverrides: Object.fromEntries(simRemoteModels), reply: simRfInfo() });
      return;
    case "POST /api/remote-model":
      handleRemoteModelSet(res, params);
      return;
    case "GET /api/remotes/diagnostics":
      handleDiagGet(res, req.url ?? "");
      return;
    case "POST /api/remotes/diagnostics":
      handleDiagSet(res, params);
      return;
    case "POST /api/sim/diagnostics": {
      // Sim only: {"scenario", "maxMs", "saved": {...}} picks what the remote does and what the hub holds.
      if (typeof params.scenario === "string") simDiag.scenario = params.scenario;
      if (Number(params.maxMs) > 0) simDiag.maxMs = Number(params.maxMs);
      if (Number(params.restartMs) >= 0 && params.restartMs !== undefined) simDiag.restartMs = Number(params.restartMs);
      if (params.saved && typeof params.saved === "object") Object.assign(simDiag.saved, params.saved);
      sendJson(res, 200, { ok: true, scenario: simDiag.scenario, maxMs: simDiag.maxMs, saved: simDiag.saved });
      return;
    }
    case "GET /api/remote-background":
      sendJson(res, 200, { ok: true, settings: simBgSettings });
      return;
    case "GET /api/remote-background/image":
      handleRemoteBackgroundImage(res, params);
      return;
    case "POST /api/remote-background":
      handleRemoteBackgroundSet(res, params);
      return;
    case "GET /api/remote-images":
      handleRemoteImagesGet(res, params);
      return;
    case "GET /api/remote-images/image":
      handleRemoteImageFile(res, params);
      return;
    case "POST /api/remote-images":
      handleRemoteImagesSet(res, params);
      return;
    case "POST /api/activity-icon":
      handleActivityIconSet(res, params);
      return;
    case "GET /api/favorites":
      handleFavoritesGet(res, params);
      return;
    case "POST /api/favorites":
      handleFavoritesSet(res, params);
      return;
    case "POST /api/remote-unpair": {
      // Like codex_webui's json_top_int(): the top-level token must be a plain
      // integer, so "2", 1.5, 1e1, 2e0 and 2.0 are all refused.
      const token = jsonTopToken(params.__raw, "slot");
      const slot = token !== null && /^-?\d+$/.test(token) ? Number(token) : NaN;
      if (!Number.isInteger(slot) || slot < 1 || slot > SIM_RF_SLOTS) {
        sendJson(res, 400, { ok: false, error: "Give the remote's slot, 1 to 6." });
        return;
      }
      if (simPairing) {
        sendJson(res, 409, { ok: false, pairing: true, error: "A pairing window is already open on the hub." });
        return;
      }
      const before = simRfInfo();
      if (!simRemotes.some((r) => r.DeviceIndex === String(slot))) {
        sendJson(res, 404, { ok: false, error: `No remote is paired in slot ${slot}.`, before });
        return;
      }
      simRemotes = simRemotes.filter((r) => r.DeviceIndex !== String(slot));
      logEvent({ kind: "remote-unpair", message: `Remote in slot ${slot} unpaired` });
      sendJson(res, 200, { ok: true, slot, code: 200, reply: JSON.stringify({ id: 1, code: 200 }), before, after: simRfInfo() });
      return;
    }
    case "GET /api/config-ready":
      sendJson(res, 200, { ok: true, ...simConfigReady });
      return;
    case "POST /api/sim/config-ready":
      // Sim only: {"ready": bool, "reason": code, "message": text} — what the
      // hub's readiness report says (reasons: engine-starting, resource-sync,
      // blank-hub-check, reload-pending, reload-stuck, starting, plugin-not-running, ...).
      simConfigReady = {
        ready: Boolean(params.ready),
        reason: String(params.reason || (params.ready ? "ready" : "starting")),
        message: params.ready ? "" : String(params.message || "The hub is still starting up."),
      };
      sendJson(res, 200, { ok: true, ...simConfigReady });
      return;
    case "GET /api/pairing":
      handlePairing(res);
      return;
    case "GET /api/pairing/find":
      handlePairingFind(res, url);
      return;
    case "POST /api/pairing/start":
      handlePairingStart(res, params);
      return;
    case "POST /api/pairing/finish":
      handlePairingFinish(res, params);
      return;
    case "POST /api/pairing/cancel":
      if (simPairTarget(res, params)) {
        // The hub asks the engine once more: a device still connected keeps
        // its pairing (here: one the sim paired before).
        simBtPairing.delete(String(params.deviceId));
        sendJson(res, 200, simBtPaired.has(String(params.deviceId)) ? { ok: true, step: "done" } : { ok: true });
      }
      return;
    case "POST /api/sim/pairing": {
      // Sim only: {"deviceId", "cookie": bool} — whether the engine holds a
      // registration for that IP device (a Sony TV); {"deviceId",
      // "btSelected": true} — the Bluetooth device picked the hub;
      // {"addSony": true} — add a Sony TV device (answers its deviceId);
      // {"clear": true} drops every registration and failure marker.
      let added = "";
      if (params.clear) {
        simCookies.clear();
        simPairingMarkers.clear();
        simBtPairing.clear();
        simBtPaired.clear();
      } else if (params.addSony) {
        added = simAddSony();
      } else if (params.deviceId && params.btSelected !== undefined) {
        const session = simBtPairing.get(String(params.deviceId));
        if (session) session.selected = Boolean(params.btSelected);
      } else if (params.deviceId) {
        if (params.cookie) simCookies.add(String(params.deviceId));
        else simCookies.delete(String(params.deviceId));
      }
      sendJson(res, 200, { ok: true, cookies: [...simCookies], ...(added ? { deviceId: added } : {}) });
      return;
    }
    case "POST /api/sim/save-fault":
      simSaveFaults = Array.isArray(params.faults) ? params.faults.map(String) : [];
      sendJson(res, 200, { ok: true, faults: simSaveFaults });
      return;
    case "POST /api/sim/send-failure":
      // Sim only: {"deviceId"|"activityId", "engineCode", "msg", "btFailed",
      // "dataDeviceId"} makes that device's sends (or that activity's starts)
      // fail as the hub's do; {"deviceId", "clear": true} or {"clear": true}
      // undoes it.
      handleSimSendFailure(res, params);
      return;
    case "POST /api/sim/multi-remote":
      // Sim only: {"on": bool} runs that hal; optional "enabled" (the saved setting, e.g. on but
      // not running after a firmware update), "halSupported" and "radioHung" (rf.info hangs).
      simMultiRemote = Boolean(params.on);
      simMultiEnabled = typeof params.enabled === "boolean" ? params.enabled : simMultiRemote;
      if (typeof params.halSupported === "boolean") simHalSupported = params.halSupported;
      if (typeof params.radioHung === "boolean") simRadioHung = params.radioHung;
      sendJson(res, 200, { ok: true, multiRemote: simMultiRemote, enabled: simMultiEnabled, halSupported: simHalSupported, radioHung: simRadioHung });
      return;
    case "GET /api/multi-remote":
      sendJson(res, 200, simMultiRemoteState());
      return;
    case "GET /api/activity-restrictions":
      sendJson(res, 200, { ok: true, activities: simRestrictions });
      return;
    case "POST /api/activity-restrictions":
      handleRestrictionsSet(res, params);
      return;
    case "POST /api/multi-remote":
      handleMultiRemoteSet(res, params);
      return;
    case "POST /api/sim/night-mode":
      if (typeof params.supported === "boolean") simNightSupported = params.supported;
      if (typeof params.enabled === "boolean") simNightEnabled = params.enabled;
      sendJson(res, 200, simNightState());
      return;
    case "POST /api/sim/ble":
      if (typeof params.supported === "boolean") simBleSupported = params.supported;
      if (typeof params.enabled === "boolean") simBleEnabled = params.enabled;
      sendJson(res, 200, simBleEnableState());
      return;
    case "GET /api/ble/enable":
      sendJson(res, 200, simBleEnableState());
      return;
    case "POST /api/ble/enable":
      if (!simBleSupported) { sendError(res, 409, "USB Bluetooth LE needs the newer hub kernel."); return; }
      if (typeof params.enabled === "boolean") simBleEnabled = params.enabled;
      sendJson(res, 200, simBleEnableState());
      return;
    case "GET /api/ble/status":
      sendJson(res, 200, simBleStatus());
      return;
    case "GET /api/ble/scan":
      sendJson(res, 200, { ok: true, devices: simBleSupported && simBleEnabled ? [
        { address: "22:33:44:55:66:77", addrType: 1, rssi: -42, name: "Sim BLE TV", uuids: ["1812"] },
        { address: "AA:BB:CC:DD:EE:FF", addrType: 0, rssi: -70, name: "", uuids: [] }
      ] : [] });
      return;
    case "POST /api/ble/pair": {
      if (!simBleSupported || !simBleEnabled) { sendError(res, 503, "codex_ble isn't answering"); return; }
      const address = String(params.address || "");
      if (!/^[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}$/.test(address)) { sendError(res, 400, "address is required"); return; }
      if (!simBleBonds.some((b) => b.address === address)) {
        simBleBonds = [...simBleBonds, { address, addrType: params.addrType === 1 ? 1 : 0, secureConnections: true }];
      }
      logEvent({ kind: "ble-pair", message: `BLE paired ${address}` });
      sendJson(res, 200, { ok: true, bonding: "started" });
      return;
    }
    case "POST /api/ble/unpair":
      simBleBonds = simBleBonds.filter((b) => b.address !== String(params.address || ""));
      sendJson(res, 200, { ok: true });
      return;
    case "GET /api/ble/bonds":
      sendJson(res, 200, { ok: true, bonds: simBleBonds });
      return;
    case "POST /api/ble/hogp/start":
    case "POST /api/ble/hogp/stop":
    case "POST /api/ble/hogp/key":
    case "POST /api/ble/gatt/connect":
    case "POST /api/ble/gatt/disconnect":
    case "POST /api/ble/gatt/write":
    case "POST /api/ble/gatt/subscribe":
      sendJson(res, 200, { ok: true });
      return;
    case "GET /api/ble/gatt/services":
      sendJson(res, 200, { ok: true, services: [{ uuid: "180f", start: 1, end: 4 }], characteristics: [{ uuid: "2a19", handle: 3, properties: 18 }] });
      return;
    case "POST /api/ble/gatt/read":
      sendJson(res, 200, { ok: true, value: "64" });
      return;
    case "POST /api/ble/devices": {
      // CommitBleDevices goes through the offline writer on a real hub;
      // the sim records it like the other device-set commits.
      logEvent({ kind: "ble-devices", message: `BLE devices saved (${(params.devices || []).length})` });
      sendJson(res, 200, { ok: true, changed: true, devices: (params.devices || []).map((d) => ({ entity: d.entity, name: d.name })) });
      return;
    }
    case "GET /api/night-mode":
      sendJson(res, 200, simNightState());
      return;
    case "POST /api/night-mode":
      handleNightModeSet(res, params);
      return;
    case "POST /api/sim/usb-eth":
      if (typeof params.supported === "boolean") simUsbEthSupported = params.supported;
      if (typeof params.enabled === "boolean") simUsbEthEnabled = params.enabled;
      if (typeof params.ehciBound === "boolean") simUsbEthEhciBound = params.ehciBound;
      if (params.adapter === null) simUsbEthAdapter = null;
      else if (params.adapter && typeof params.adapter === "object") simUsbEthAdapter = { ...params.adapter };
      if (params.state === null) simUsbEthForcedState = null;
      else if (typeof params.state === "string") simUsbEthForcedState = { state: params.state, reason: String(params.reason || "") };
      // How the cable fares: "separate" (on another network than the hub's
      // gateway: only an extra address), "gatewayLost" (the gateway stopped
      // answering through it: gateway_unreachable), "wifiNeedsRestart" (the
      // egress guard predates its Wi-Fi watchdog: Wi-Fi off waits for a restart).
      if (typeof params.separate === "boolean") simUsbEthSeparate = params.separate;
      if (typeof params.gatewayLost === "boolean") simUsbEthGatewayLost = params.gatewayLost;
      if (typeof params.wifiNeedsRestart === "boolean") simUsbEthNeedsRestart = params.wifiNeedsRestart;
      sendJson(res, 200, simUsbEthState());
      return;
    case "POST /api/sim/usb-wifi":
      if (typeof params.supported === "boolean") simUsbWifiSupported = params.supported;
      if (typeof params.enabled === "boolean") simUsbWifiEnabled = params.enabled;
      if (params.radio === "usb" || params.radio === "builtin") simUsbWifiRadio = params.radio;
      if (typeof params.driver === "string") simUsbWifiDriver = params.driver;
      if (typeof params.chip === "string") simUsbWifiChip = params.chip;
      if (typeof params.country === "string") simUsbWifiCountry = params.country;
      sendJson(res, 200, simUsbWifiState());
      return;
    case "GET /api/usb-wifi":
      sendJson(res, 200, simUsbWifiState());
      return;
    case "POST /api/usb-wifi":
      handleUsbWifiSet(res, params);
      return;
    case "GET /api/usb-eth":
      sendJson(res, 200, simUsbEthState());
      return;
    case "GET /api/network-overview":
      sendJson(res, 200, simNetworkOverview());
      return;
    case "POST /api/usb-eth":
      handleUsbEthSet(res, params);
      return;
    case "POST /api/remote-pair":
      await handleRemotePair(res, params);
      return;
    case "POST /api/sim/remotes":
      // Sim only: set the radio's slot table, e.g. {"devices":[{"EquadID":"16417","SkinId":"5","DeviceIndex":"1"}]};
      // "partial": true when a paired remote may be missing from it.
      if (!Array.isArray(params.devices)) {
        sendError(res, 400, "body must contain a devices array");
        return;
      }
      simRemotes = params.devices.map((d, i) => ({
        EquadID: String(d.EquadID ?? ""),
        SkinId: String(d.SkinId ?? ""),
        DeviceIndex: String(d.DeviceIndex ?? i + 1),
        RFID: String(d.RFID ?? 1000000001 + i)
      }));
      simRemotesPartial = params.partial === true;
      sendJson(res, 200, { ok: true, reply: simRfInfo() });
      return;
    case "GET /api/bt-call":
    case "POST /api/bt-call":
      sendJson(res, 200, { ok: true, action: String(params.action || ""), reply: "sim stub: no bluetooth hardware" });
      return;
    case "GET /api/bt-text-status":
      sendJson(res, 200, {
        ok: true,
        state: "sim",
        detail: "SIMULATED HUB — no Bluetooth FIFO runtime",
        sent: 0,
        skipped: 0
      });
      return;
    case "GET /api/capture":
    case "POST /api/capture":
      handleCapture(res);
      return;
    case "POST /api/sim/capture-next":
      captureArmed = true;
      sendJson(res, 200, { ok: true, armed: true });
      return;
    case "POST /api/ir-test-learned":
      handleIrTestLearned(res, params);
      return;
    case "POST /api/ir-batch-send":
      await handleIrBatchSend(res, params);
      return;
    case "POST /api/ir-cancel":
      handleIrCancel(res, params);
      return;
    case "POST /api/ir-lab-target":
      handleIrLabTarget(res);
      return;
    case "POST /api/ir-lab-clear":
      handleIrLabClear(res, params);
      return;
    case "POST /api/irdb-import":
      handleIrdbImport(res, params);
      return;
    case "POST /api/catalog-import":
      handleCatalogImport(res, params);
      return;
    case "GET /api/remotecentral-fetch":
    case "POST /api/remotecentral-fetch":
      handleRemoteCentralFetch(res, params);
      return;
    case "GET /api/version":
      sendJson(res, 200, {
        ok: true,
        product: "melodious",
        version: "1.3.0",
        api: 1,
        update: { protocol: 0 },
        features: [
          "activity-save", "activity-sync", "catalog-import", "device-commands",
          "androidtv-devices", "androidtv-inputs", "device-screen", "device-settings", "favorites", "ha-devices", "ha-devices-v2",
          "ha-state", "home-control-devices", "import-raw", "irdb-import", "remote-background", "remote-diagnostics", "remote-pair", "remote-images", "switch2-wake", "wol-devices",
          ...(simNightSupported ? ["night-mode"] : []),
          ...(simBleSupported && simBleEnabled ? ["ble-devices"] : [])
        ],
        usbWifiSupported: simUsbWifiSupported,
        hubId: SIM_HUB_ID,
        webuiAuthEnabled: false,
        catalogProtocols: { bundled: true, builtin: BUILTIN_SIM_PROTOCOLS.map((p) => p.Name) }
      });
      return;
    case "GET /api/update-status":
      sendJson(res, 200, {
        ok: true,
        version: "1.3.0",
        repo: "https://github.com/schlambos/harmony-hub-control",
        files: []
      });
      return;
    case "GET /api/system-status":
      sendJson(res, 200, {
        ok: true,
        firmware: "SIMULATED HUB",
        uptime: "0h 0m",
        memTotal: "",
        memory: "",
        uname: "SIMULATED HUB — no live device",
        mounts: "",
        processes: "",
        logs: "SIMULATED HUB — no logs",
        lastBoot: "SIMULATED HUB — no breadcrumb",
        authMode: "open on local network"
      });
      return;
    default:
      sendError(res, 404, "not found");
  }
}

function placeholderPage(res) {
  const body = [
    "<!doctype html><html><head><meta charset=\"utf-8\"><title>SIMULATED HUB</title></head><body>",
    "<h1>SIMULATED HUB — no live device</h1>",
    "<p>Drop the web UI build into <code>tools/webui-sim/public/</code> to serve it here.</p>",
    "<ul>",
    "<li><a href=\"/api/activity-config\">/api/activity-config</a></li>",
    "<li><a href=\"/api/activity-state\">/api/activity-state</a></li>",
    "<li><a href=\"/api/inventory\">/api/inventory</a></li>",
    "<li><a href=\"/api/sim/events\">/api/sim/events</a></li>",
    "</ul></body></html>"
  ].join("\n");
  res.writeHead(200, {
    "Content-Type": "text/html; charset=utf-8",
    "Content-Length": Buffer.byteLength(body),
    "Cache-Control": "no-store"
  });
  res.end(body);
}

function serveStatic(res, pathname) {
  let rel;
  try {
    rel = decodeURIComponent(pathname);
  } catch {
    sendError(res, 400, "bad path");
    return;
  }
  const resolved = path.resolve(PUBLIC_DIR, `.${rel}`);
  if (resolved !== PUBLIC_DIR && !resolved.startsWith(PUBLIC_DIR + path.sep)) {
    sendError(res, 403, "forbidden");
    return;
  }
  let stat = fs.statSync(resolved, { throwIfNoEntry: false });
  let file = resolved;
  if (stat && stat.isDirectory()) {
    file = path.join(resolved, "index.html");
    stat = fs.statSync(file, { throwIfNoEntry: false });
  }
  if (!stat || !stat.isFile()) {
    // SPA fallback: extensionless paths serve the app shell.
    if (!path.extname(resolved)) {
      const index = path.join(PUBLIC_DIR, "index.html");
      const indexStat = fs.statSync(index, { throwIfNoEntry: false });
      if (indexStat && indexStat.isFile()) {
        file = index;
        stat = indexStat;
      } else {
        placeholderPage(res);
        return;
      }
    } else {
      sendError(res, 404, "not found");
      return;
    }
  }
  const type = MIME[path.extname(file).toLowerCase()] || "application/octet-stream";
  res.writeHead(200, {
    "Content-Type": type,
    "Content-Length": stat.size,
    "Cache-Control": "no-cache"
  });
  fs.createReadStream(file).pipe(res);
}

const server = http.createServer((req, res) => {
  try {
    const url = new URL(req.url || "/", `http://${HOST}:${PORT}`);
    const pathname = url.pathname;
    if (pathname.startsWith("/api/")) {
      handleApi(req, res, pathname, url).catch((error) => {
        if (!res.headersSent) sendError(res, 500, `internal error: ${error.message}`);
        else res.end();
      });
      return;
    }
    if (pathname.startsWith("/export/")) {
      if (req.method !== "GET") {
        sendError(res, 405, "method not allowed");
        return;
      }
      handleExport(res, pathname);
      return;
    }
    if (pathname === "/import" && req.method === "POST") {
      parseParams(req, url)
        .then((params) => handleImportForm(res, params))
        .catch((error) => {
          if (!res.headersSent) sendError(res, error.status || 413, error.message || "bad request body");
          else res.end();
        });
      return;
    }
    if (pathname.startsWith("/ir/") && req.method === "POST") {
      parseParams(req, url)
        .then((params) => handleIrForm(res, pathname, params))
        .catch((error) => {
          if (!res.headersSent) sendError(res, error.status || 413, error.message || "bad request body");
          else res.end();
        });
      return;
    }
    if (req.method !== "GET" && req.method !== "HEAD") {
      sendError(res, 405, "method not allowed");
      return;
    }
    serveStatic(res, ASSET_ALIASES[pathname] ?? pathname);
  } catch (error) {
    if (!res.headersSent) sendError(res, 500, `internal error: ${error.message}`);
    else res.end();
  }
});

try {
  loadFixture();
  resetSimRemotes();
} catch (error) {
  console.error(`Failed to load fixture ${FIXTURE_PATH}: ${error.message}`);
  process.exit(1);
}

server.listen(PORT, HOST, () => {
  const activityCount = activities().length;
  const deviceCount = devicesWithFeatures().length;
  console.log("");
  console.log("============================================================");
  console.log(" SIMULATED HUB — no live device");
  console.log(" harmony-hub-control web UI simulator (offline mock API)");
  console.log(` Listening:    http://${HOST}:${PORT}`);
  console.log(` Fixture:      ${FIXTURE_PATH}`);
  console.log(` Static root:  ${PUBLIC_DIR}`);
  console.log(` Loaded:       ${activityCount} activities, ${deviceCount} devices, revision ${state.revision}`);
  console.log(" This server NEVER contacts 192.168.0.123 or any real hub.");
  console.log(" Debug:        GET /api/sim/events   POST /api/sim/reset");
  console.log("============================================================");
});

server.on("error", (error) => {
  console.error(`Server failed to start on http://${HOST}:${PORT} — ${error.message}`);
  process.exit(1);
});
