/* Generic plugin management and pairing routes for the offline web simulator.
 * MPK inspection parses the real package framing; pairing is only a timed fake
 * and never opens a radio or any network connection. */
import fs from "node:fs";
import path from "node:path";
import crypto from "node:crypto";
import { fileURLToPath } from "node:url";

const SIM_DIR = path.dirname(fileURLToPath(import.meta.url));
const PLUGIN_DIR = path.join(SIM_DIR, "../../payload/plugins");
const installed = new Map();
const devices = new Map();
let pairing = null;

function send(res, status, payload) {
  const body = `${JSON.stringify(payload)}\n`;
  res.writeHead(status, {
    "Content-Type": "application/json; charset=utf-8",
    "Content-Length": Buffer.byteLength(body),
    "Cache-Control": "no-store",
  });
  res.end(body);
}

function error(res, status, code, message = code) {
  send(res, status, { ok: false, error: { code, message } });
}

function bundled() {
  const result = new Map();
  // Some tests copy only server.mjs and public/ to a temporary directory.
  // Those copies have no payload/plugins tree and simply start with no plugins.
  if (!fs.existsSync(PLUGIN_DIR)) return result;
  for (const entry of fs.readdirSync(PLUGIN_DIR, { withFileTypes: true })) {
    if (!entry.isDirectory()) continue;
    const file = path.join(PLUGIN_DIR, entry.name, "manifest.json");
    if (!fs.existsSync(file)) continue;
    const manifest = JSON.parse(fs.readFileSync(file, "utf8"));
    result.set(manifest.id, { manifest, rollback: false });
  }
  return result;
}

export function resetPluginSim() {
  installed.clear();
  for (const [id, value] of bundled()) installed.set(id, value);
  devices.clear();
  pairing = null;
}

resetPluginSim();

function packageParts(params) {
  const bytes = params.__binary;
  if (!Buffer.isBuffer(bytes) || bytes.length < 8 || bytes.toString("ascii", 0, 4) !== "MPK1") {
    throw Object.assign(new Error("bad_package"), { status: 422, code: "bad_package" });
  }
  const manifestLength = bytes.readUInt32BE(4);
  if (!manifestLength || manifestLength > 16 * 1024 || manifestLength + 8 >= bytes.length || bytes.length > 256 * 1024) {
    throw Object.assign(new Error("bad_manifest"), { status: 422, code: "bad_manifest" });
  }
  try {
    const manifest = JSON.parse(bytes.toString("utf8", 8, 8 + manifestLength));
    return { manifest, size: bytes.length };
  } catch {
    throw Object.assign(new Error("bad_manifest"), { status: 422, code: "bad_manifest" });
  }
}

function pairResult(session) {
  const age = Date.now() - session.at;
  if (session.refused && age >= 500) session.state = "error";
  else if (age >= 900) session.state = "success";
  else if (age >= 600) session.state = "saving";
  else if (age >= 250) session.state = "connecting";
  else session.state = "searching";
  const result = {
    state: session.state,
    sessionId: session.sessionId,
    deviceId: session.deviceId,
    paired: session.state === "success",
  };
  if (session.state === "success") {
    result.settings = { typeId: "wii", values: { mac: session.mac } };
  } else if (session.state === "error") {
    result.error = "The Wii refused pairing. Keep it in SYNC mode and try again.";
  }
  return result;
}

function handlePair(res, params) {
  const pluginId = String(params.id || "");
  const action = String(params.action || "");
  const body = params.params && typeof params.params === "object" ? params.params : {};
  if (!installed.has(pluginId)) {
    error(res, 404, "plugin_not_installed", "The plugin is not installed.");
    return;
  }
  if (action === "start") {
    const deviceId = String(body.deviceId || body.id || "");
    if (!/^[a-z0-9][a-z0-9_-]{0,47}$/.test(deviceId)) {
      error(res, 422, "invalid", "Invalid Wii device ID.");
      return;
    }
    const mac = String(body.mac || body.values?.mac || "");
    if (mac === "00:00:00:00:00:01") {
      error(res, 503, "unavailable", "No Bluetooth adapter is available.");
      return;
    }
    if (mac === "00:00:00:00:00:02") {
      error(res, 409, "busy", "The Bluetooth radio is busy.");
      return;
    }
    const sessionId = `pair${crypto.randomBytes(8).toString("hex")}`;
    pairing = {
      pluginId, deviceId, sessionId, at: Date.now(),
      mac: mac || "AA:BB:CC:11:22:33",
      refused: mac === "00:00:00:00:00:03",
      state: "searching",
    };
    send(res, 200, { ok: true, result: pairResult(pairing) });
    return;
  }
  if (!pairing || pairing.pluginId !== pluginId || (body.sessionId && body.sessionId !== pairing.sessionId)) {
    error(res, 409, "invalid", "That pairing session is no longer active. Start again.");
    return;
  }
  if (action === "cancel") {
    const sessionId = pairing.sessionId;
    pairing = null;
    send(res, 200, { ok: true, result: { state: "idle", sessionId } });
    return;
  }
  if (action === "status" || action === "submit") {
    send(res, 200, { ok: true, result: pairResult(pairing) });
    return;
  }
  error(res, 422, "invalid", "Unknown pairing action.");
}

/** Returns true when the route belonged to the generic plugin API. */
export function handlePluginApi(req, res, route, params) {
  if (route === "GET /api/plugins/v1") {
    send(res, 200, { ok: true, plugins: [...installed.values()] });
    return true;
  }
  if (route === "GET /api/plugins/v1/health") {
    send(res, 200, { workers: [...installed.values()].map(({ manifest }) => ({
      id: manifest.id, generation: 1, minor: 1, health: "ready", pid: 1000,
      radio: (manifest.capabilities || []).includes("radio"),
      sent: 0, dropped: 0, expired: 0, failed: 0, devices: [],
    })) });
    return true;
  }
  if (route === "POST /api/plugins/v1/inspect" || route === "POST /api/plugins/v1/install") {
    try {
      const { manifest, size } = packageParts(params);
      if (route.endsWith("/install")) installed.set(manifest.id, { manifest, rollback: false });
      send(res, 200, { ok: true, size, manifest });
    } catch (cause) {
      error(res, cause.status || 422, cause.code || "bad_package", cause.message);
    }
    return true;
  }
  if (route === "POST /api/plugins/v1/rollback" || route === "POST /api/plugins/v1/remove") {
    const id = String(params.id || "");
    if (route.endsWith("/remove")) installed.delete(id);
    send(res, 200, { ok: true });
    return true;
  }
  if (route === "GET /api/plugins/v1/devices") {
    const pluginId = String(params.pluginId || "");
    send(res, 200, { ok: true, devices: [...devices.values()].filter((device) => device.pluginId === pluginId) });
    return true;
  }
  if (route === "POST /api/plugins/v1/devices") {
    const pluginId = String(params.pluginId || "");
    const item = installed.get(pluginId);
    const type = item?.manifest.types?.find((candidate) => candidate.id === params.typeId);
    const deviceId = String(params.deviceId || "");
    if (!item || !type || !/^[a-z0-9][a-z0-9_-]{0,47}$/.test(deviceId)) {
      error(res, 422, "invalid_device_settings", "Invalid plugin device settings.");
      return true;
    }
    const values = params.values && typeof params.values === "object" ? params.values : {};
    for (const field of type.settings || []) {
      if (field.required && (values[field.id] === undefined || values[field.id] === "")) {
        error(res, 422, "invalid_device_settings", `${field.label} is required.`);
        return true;
      }
    }
    const revision = crypto.randomBytes(12).toString("hex");
    const record = { pluginId, deviceId, typeId: params.typeId, name: String(params.name || ""), values, revision };
    devices.set(`${pluginId}:${deviceId}`, record);
    send(res, 200, { ok: true, deviceId, revision });
    return true;
  }
  if (route === "POST /api/plugins/v1/pair") {
    handlePair(res, params);
    return true;
  }
  return false;
}
