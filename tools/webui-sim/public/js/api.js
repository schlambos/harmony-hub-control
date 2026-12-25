import { serializeForm, extractMsgDiv } from "./setup-parsers.js";

/* The hub's 507 refusal (32 MB stage 1: a save is refused before anything
   is written when free memory can't cover it safely). Whatever wording a
   hub build sends, a save path shows this: what happened, that nothing
   changed, and what to do — try again in a moment, restart if it keeps
   happening. */
export const LOW_MEMORY_MESSAGE =
  "Not enough free memory on this hub right now to save safely. Nothing was changed; try again in a moment, and restart the hub if it keeps happening.";

export class ApiError extends Error {
  // data: the hub's JSON answer, when it sent one (e.g. { restricted: true }).
  constructor(message, status, data = null) {
    super(message);
    this.name = "ApiError";
    this.status = status;
    this.data = data;
  }
}

async function request(path, { method = "GET", body, form, rawBody, binaryBody } = {}) {
  // Hub state must never be served stale from the browser cache.
  const options = { method, cache: "no-store", headers: {} };
  if (form !== undefined) {
    const params = form instanceof URLSearchParams ? form : new URLSearchParams(form);
    options.headers["Content-Type"] = "application/x-www-form-urlencoded";
    options.body = params.toString();
  } else if (binaryBody !== undefined) {
    options.headers["Content-Type"] = "application/octet-stream";
    options.body = binaryBody;
  } else if (rawBody !== undefined) {
    // A body that is already JSON text, sent as it is (no re-encoding).
    options.headers["Content-Type"] = "application/json";
    options.body = String(rawBody);
  } else if (body !== undefined) {
    options.headers["Content-Type"] = "application/json";
    options.body = JSON.stringify(body);
  }

  let response;
  try {
    response = await fetch(path, options);
  } catch (networkError) {
    // fetch rejects with a TypeError when no server answers at all.
    throw new ApiError("Sim server not reachable", 0);
  }

  const raw = await response.text();
  // A busy hub says when to come back (503 with Retry-After, in seconds).
  const fail = (message, data = null) => {
    const error = new ApiError(message, response.status, data);
    const after = Number(response.headers?.get?.("Retry-After"));
    if (Number.isFinite(after) && after > 0) error.retryAfter = after;
    return error;
  };
  let json = null;
  if (raw) {
    try {
      json = JSON.parse(raw);
    } catch (_) {
      throw fail(response.status === 507 ? LOW_MEMORY_MESSAGE : raw.trim().slice(0, 120) || `HTTP ${response.status}`);
    }
  }

  if (!response.ok || (json && json.ok === false)) {
    const reason = json?.error;
    const message = typeof reason === "string" ? reason :
      (reason && typeof reason === "object" ? (reason.message || reason.code) : null) || json?.message;
    throw fail(response.status === 507 ? LOW_MEMORY_MESSAGE : message || `HTTP ${response.status}`, json);
  }
  return json ?? { ok: true };
}

export function getConfig() {
  return request("/api/activity-config");
}

export function getState() {
  return request("/api/activity-state");
}

// Cheap liveness check: the hub returns "unchanged" (304) unless its
// stateVersion has moved past `version`, so this can be polled often without a
// full engine round-trip. Pass null/"" to force a full read.
export function getStateDigest(version) {
  const v = version == null || version === "" ? "" : String(version);
  return request("/api/state?version=" + encodeURIComponent(v));
}

// Volatile Home Assistant device state pushed by ha-melodious. Returns
// changed:false (code 304) when `since` matches the current fresh version.
export function getHaState(since) {
  const s = since == null || since === "" ? "" : String(since);
  return request("/api/ha-state?since=" + encodeURIComponent(s));
}

export function runActivity(activityId) {
  return request("/api/activity-run", {
    method: "POST",
    form: { activityId: String(activityId) },
  });
}

export function saveActivity({ baseRevision, activityList, mapList, functionList, syncRemote }) {
  return request("/api/activity-save", {
    method: "POST",
    body: { baseRevision, activityList, mapList, functionList, syncRemote },
  });
}

// Publish the saved setup to the paired remotes again, without a change.
export function syncActivities() {
  return request("/api/activity-sync", { method: "POST" });
}

// Store an activity icon (70x70 PNG and its 38x38 thumbnail, data: URLs);
// answers its ImageKey, which the activity carries from its next save.
export function saveActivityIcon({ image, thumbnail }) {
  return request("/api/activity-icon", { method: "POST", body: { image, thumbnail } });
}

// Every activity's time restrictions: { activities: { "<id>": [{ days, start, end }] } }.
export function getActivityRestrictions() {
  return request("/api/activity-restrictions");
}

// Replace one activity's windows; an empty list lifts its restrictions.
// Answers with every activity's restrictions after the save.
export function saveActivityRestrictions({ activityId, windows }) {
  return request("/api/activity-restrictions", {
    method: "POST",
    body: { activityId: String(activityId), windows },
  });
}

export function powerOff() {
  return runActivity(-1);
}

// One device's power and timing settings; body from deviceSettingsRequest().
export function saveDeviceSettings({ deviceId, settings }) {
  return request("/api/device-settings", {
    method: "POST",
    body: { deviceId, settings },
  });
}

// Make, rebuild or remove one device's Touch screen; the hub builds it from
// the device's commands.
export function saveDeviceScreen({ deviceId, remove = false }) {
  return request("/api/device-screen", {
    method: "POST",
    body: { deviceId: String(deviceId), remove },
  });
}

// What the hub believes each device is on: { trackedInputs: { "<id>": "HDMI 2"
// | null } }. Devices that report their own state (Home Assistant, network
// TVs) are not in it (docs/API.md "Tracked device input").
export function getDeviceState() {
  return request("/api/device-state");
}

// Tell the hub what a device is really on. Sends nothing: no infrared, no
// Bluetooth, no network command; only the hub's own record changes.
export function setDeviceState({ deviceId, value }) {
  return request("/api/device-state", {
    method: "POST",
    body: { deviceId: String(deviceId), state: "Input", value: String(value) },
  });
}

// Only the keys changed in the picker are sent; the hub keeps the other choices.
export async function saveDeviceKeys({ deviceId, changes, reset = false }) {
  const body = reset
    ? { deviceId: String(deviceId), resetKeys: true }
    : {
        deviceId: String(deviceId),
        hardKeys: Object.fromEntries([...changes].map(([key, command]) =>
          [key, command === null ? { clear: true } : { command }])),
      };
  const result = await request("/api/device-screen", { method: "POST", body });
  if (result.keysEdited !== true) throw new Error("Update the hub to edit remote screen keys.");
  return result;
}

// Row edits for one device's screen (#310): the name, icon, place and hidden
// state of the rows the editor shows. The hub rebuilds the screen from the
// device's commands and applies them, so they survive the next rebuild.
export async function saveDeviceScreenRows({ deviceId, rows }) {
  const result = await request("/api/device-screen", {
    method: "POST",
    body: { deviceId: String(deviceId), rows },
  });
  if (result.rowsEdited !== true) throw new Error("Update the hub to edit remote screen rows.");
  return result;
}

// Whether the hub may take a resource restore yet: { ready, reason, message }.
// codex_webui answers from the codexactivity worker's readiness report
// (render_config_ready_json); POST /import refuses with 503 until ready.
export function getConfigReady() {
  return request("/api/config-ready");
}

// The hub's version, API features and id. An older hub has no such route:
// callers treat a failure as "no raw import, no hub id".
export function getHubVersion() {
  return request("/api/version");
}

export function getPlugins() {
  return request("/api/plugins/v1");
}

export function getPluginHealth() {
  return request("/api/plugins/v1/health");
}

export function uploadPlugin(file, { inspect = false } = {}) {
  const path = inspect ? "/api/plugins/v1/inspect" : "/api/plugins/v1/install";
  return request(path, { method: "POST", binaryBody: file });
}

export function changePlugin(id, { rollback = false } = {}) {
  const path = rollback ? "/api/plugins/v1/rollback" : "/api/plugins/v1/remove";
  return request(path, { method: "POST", body: { id } });
}

export function getPluginDevices(pluginId) {
  return request(`/api/plugins/v1/devices?${new URLSearchParams({ pluginId })}`);
}

export function savePluginDevice(body) {
  return request("/api/plugins/v1/devices", { method: "POST", body });
}

export function startPluginPairing(pluginId, params) {
  return request("/api/plugins/v1/pair", {
    method: "POST", body: { id: pluginId, action: "start", params },
  });
}

export function getPluginPairing(pluginId, sessionId) {
  return request("/api/plugins/v1/pair", {
    method: "POST", body: { id: pluginId, action: "status", params: { sessionId } },
  });
}

export function submitPluginPairing(pluginId, sessionId, params = {}) {
  return request("/api/plugins/v1/pair", {
    method: "POST", body: { id: pluginId, action: "submit", params: { ...params, sessionId } },
  });
}

export function cancelPluginPairing(pluginId, sessionId) {
  return request("/api/plugins/v1/pair", {
    method: "POST", body: { id: pluginId, action: "cancel", params: { sessionId } },
  });
}

// POST /api/import: the backup is the raw request body (no URL-encoding, so
// it fits the hub's 2 MiB raw limit instead of 1 MiB of form). `options`:
// force, accounts (also bring the Logitech account files), only ("devices").
// The answer: { ok, message, source, restored[], skipped[], rebootRecommended }.
export function postHubImport(target, rawText, { force = false, accounts = false, only = "" } = {}) {
  const query = new URLSearchParams({ target });
  if (force) query.set("force", "1");
  if (accounts) query.set("accounts", "1");
  if (only) query.set("only", only);
  return request(`/api/import?${query.toString()}`, { method: "POST", rawBody: rawText });
}

// The hub's RF remotes: { pairing } while a pairing window is open, else
// { reply } with hal's raw rf.info answer (remotes-model.js parses it).
export function getRemotes() {
  return request("/api/remotes");
}

// Which model a paired remote with a screen is, by its rfid; skinId 0 goes
// back to automatic. Answers { modelOverrides, reply } as getRemotes() does.
export function setRemoteModel({ rfid, skinId }) {
  return request("/api/remote-model", { method: "POST", body: { rfid, skinId } });
}

// Remote setup diagnostics (#422, #380, #278): the hub's saved setup, the
// paired remotes, what the 5-minute capture is doing and a plain-English
// verdict. `lines` adds the captured lines, already masked on the hub.
export function getRemoteDiagnostics({ lines = false } = {}) {
  return request(`/api/remotes/diagnostics${lines ? "?lines=1" : ""}`);
}

// action: "start" or "stop". `restart` starts over when a capture is running.
export function setRemoteDiagnostics(action, { restart = false } = {}) {
  return request("/api/remotes/diagnostics", {
    method: "POST",
    body: restart ? { action, restart: true } : { action },
  });
}

// #278: "Repair hub setup". A hub that Logitech's cloud activated in mode 2
// keeps that mode after it is rooted, so a screen remote pairs and never
// syncs. The hub saves a copy of its setup file, changes the mode to 3 and
// restarts. Only sent after the person has read what it will do.
export function repairHubSetup() {
  return request("/api/remotes/diagnostics", {
    method: "POST",
    body: { action: "repair_hub_setup", confirm: true },
  });
}

// Send the hub's live account only after the diagnostics card's explicit
// confirmation. The hub answers with a status message, never account data.
export function sendHubAccount({ slot, confirm = false } = {}) {
  return request("/api/remotes/diagnostics", {
    method: "POST",
    body: { action: "send_hub_account", slot: Number(slot), confirm: confirm === true },
  });
}

// Open the hub's pairing window and wait for it to close (up to `seconds`
// plus a little). Answers with the slot table from before and after.
export function pairRemote({ seconds }) {
  return request("/api/remote-pair", { method: "POST", body: { seconds } });
}

// Unpair the remote in one radio slot (1–6).
export function unpairRemote({ slot }) {
  return request("/api/remote-unpair", { method: "POST", body: { slot } });
}

// The paired screen remote's settings ({ settings }, null before one has
// synced with the hub); remote-background-model.js reads its background.
export function getRemoteBackground() {
  return request("/api/remote-background");
}

// A device's favorite channels, as the remote lists them: { exists,
// canCreate, reason, etag, count, max, positions: [{ number, name, station,
// image, logo, stored }] } (positions is absent when there are none).
export function getFavorites(deviceId) {
  return request(`/api/favorites?deviceId=${encodeURIComponent(deviceId)}`);
}

// Replace a device's favorites: { deviceId, etag, positions, logos } as
// favorites-model.js builds it. Answers the new list.
export function saveFavorites(body) {
  return request("/api/favorites", { method: "POST", body });
}

// { action: "upload", image, thumbnail } (PNG data URLs, 240x320 and 60x80),
// { action: "select", image: "<name>.png" } or { action: "default" }.
export function setRemoteBackground(body) {
  return request("/api/remote-background", { method: "POST", body });
}

// Multiple remotes of one model (experimental): state, and switching it (the hub reboots).
export function getMultiRemote() {
  return request("/api/multi-remote");
}

// `force` (off only) skips the hub's check of the radio's slot table, for a radio that stopped answering.
export function setMultiRemote({ enabled, force = false }) {
  return request("/api/multi-remote", { method: "POST", body: force ? { enabled, force: true } : { enabled } });
}

// Night mode for the hub's front light (Linux 6.18 kernel only): { ok, supported, enabled,
// findSupported }. A hub older than this route answers 404, which callers treat as unsupported.
export function getNightMode() {
  return request("/api/night-mode");
}

// Turn night mode on or off: answers the new state. A hub without the kernel driver refuses (409).
export function setNightMode({ enabled }) {
  return request("/api/night-mode", { method: "POST", body: { enabled: Boolean(enabled) } });
}

// USB Ethernet over a self-powered OTG micro-USB adapter (docs/USB_ETHERNET.md):
// status, and how the cable is used.
/* -- USB Bluetooth LE dongle (codex_ble on hci1, W7) ----------------------- */
export function getBleEnable() {
  return request("/api/ble/enable");
}

export function setBleEnabled(enabled) {
  return request("/api/ble/enable", { method: "POST", body: { enabled: Boolean(enabled) } });
}

export function getBleStatus() {
  return request("/api/ble/status");
}

export function scanBle({ secs = 5, active = true } = {}) {
  return request(`/api/ble/scan?secs=${encodeURIComponent(secs)}&active=${active ? 1 : 0}`);
}

export function pairBle({ address, addrType = 0 }) {
  return request("/api/ble/pair", { method: "POST", body: { address, addrType } });
}

export function unpairBle({ address, addrType = 0 }) {
  return request("/api/ble/unpair", { method: "POST", body: { address, addrType } });
}

export function getBleBonds() {
  return request("/api/ble/bonds");
}

export function startBleHogp() {
  return request("/api/ble/hogp/start", { method: "POST", body: {} });
}

export function stopBleHogp() {
  return request("/api/ble/hogp/stop", { method: "POST", body: {} });
}

export function sendBleHogpKey(key) {
  return request("/api/ble/hogp/key", { method: "POST", body: { key } });
}

export function saveBleDevices(devices) {
  return request("/api/ble/devices", { method: "POST", body: { devices } });
}

export function getUsbEth() {
  return request("/api/usb-eth");
}

// Any of: { enabled } (on/off), { wifiOff } (Wi-Fi off while the cable
// works), { ipMode: "dhcp" } or { ipMode: "static", address, netmask, gateway, dns1, dns2 }.
export function setUsbEth({ enabled, wifiOff, ipMode, address, netmask, gateway, dns1, dns2 } = {}) {
  const body = {};
  if (typeof enabled === "boolean") body.enabled = enabled;
  if (typeof wifiOff === "boolean") body.wifiOff = wifiOff;
  if (ipMode === "dhcp") body.ipMode = "dhcp";
  if (ipMode === "static") {
    Object.assign(body, { ipMode, address: address ?? "", netmask: netmask ?? "", gateway: gateway ?? "", dns1: dns1 ?? "", dns2: dns2 ?? "" });
  }
  return request("/api/usb-eth", { method: "POST", body });
}

// External USB Wi-Fi (5 GHz) dongle (docs/USB_5GHZ_WIFI.md): the toggle,
// the active radio (usb|builtin) and its driver/chip. Unsupported means the
// stock kernel: the switch shows disabled and the hub refuses to save.
export function getUsbWifi() {
  return request("/api/usb-wifi");
}

export function setUsbWifi({ enabled }) {
  return request("/api/usb-wifi", { method: "POST", body: { enabled: Boolean(enabled) } });
}

// Wi-Fi, the adapter, the routing table and DNS (read-only; heavier than
// getUsbEth, so the Wired Ethernet page loads it less often).
export function getNetworkOverview() {
  return request("/api/network-overview");
}

export function importCatalog({ deviceId, commands, protocols }) {
  const body = Array.isArray(protocols) && protocols.length
    ? { deviceId, commands, protocols }
    : { deviceId, commands };
  return request("/api/catalog-import", {
    method: "POST",
    body,
  });
}

// `status` and `holdId` are for hold-to-repeat only (views/key-repeat.js):
// "press" | "hold" | "release" for one hold. A plain send leaves them out
// and the hub presses and releases once. A tap always answers ok:true; one
// that didn't go out says "sent": false (docs/API.md "Send failures") and
// throws here like a failed hold, with the reply in error.data.
export async function irSend({ deviceId, command, functionId, activityId, status, holdId }) {
  const form = {
    deviceId: String(deviceId),
    command: String(command),
  };
  if (functionId != null && functionId !== "") form.functionId = String(functionId);
  if (activityId != null && activityId !== "") form.activityId = String(activityId);
  if (status) form.status = String(status);
  if (holdId) form.holdId = String(holdId);
  const reply = await request("/api/ir-send", { method: "POST", form });
  if (reply?.sent === false) {
    throw new ApiError(typeof reply.reply === "string" && reply.reply ? reply.reply : "The command wasn't sent.", 200, reply);
  }
  return reply;
}

// Which devices pair with something, and what the hub's files say about each
// (codex_webui.c render_pairing_json; no network probe, cheap to ask).
export function getPairing() {
  return request("/api/pairing");
}

/* Pairing a device the stock engine pairs (a Sony TV, a stock Bluetooth
   device): docs/API.md "Pairing". Each answers { ok, step }. */
export function findPairingHost(deviceId) {
  return request(`/api/pairing/find?deviceId=${encodeURIComponent(deviceId)}`);
}

export function startPairing({ deviceId, host }) {
  return request("/api/pairing/start", { method: "POST", body: host ? { deviceId, host } : { deviceId } });
}

export function finishPairing({ deviceId, host, code }) {
  const body = { deviceId };
  if (host) body.host = host;
  if (code) body.code = code;
  return request("/api/pairing/finish", { method: "POST", body });
}

export function cancelPairing(deviceId) {
  return request("/api/pairing/cancel", { method: "POST", body: { deviceId } });
}

/* The same, as the page goes away: keepalive lets the request outlive it. */
export function cancelPairingOnExit(deviceId) {
  fetch("/api/pairing/cancel", {
    method: "POST", keepalive: true, cache: "no-store",
    headers: { "Content-Type": "application/json" }, body: JSON.stringify({ deviceId }),
  }).catch(() => {});
}

// Sim-only debug log (the simulator serves it at /api/sim/events). The path is
// assembled at runtime so no routable /sim/ URL survives into the production
// bundle; the production shell never calls this (gated on HARMONY_SIM).
/* -- network Android/Google TVs (codex_androidtv, proxied by codex_webui) -- */

export function getAndroidTvStatus() {
  return request("/api/androidtv/status");
}

export function discoverTvs() {
  return request("/api/androidtv/discover");
}

export function startTvPairing({ host, name }) {
  return request("/api/androidtv/pair-start", { method: "POST", body: { host, name } });
}

export function getTvPairing() {
  return request("/api/androidtv/pair-status");
}

export function finishTvPairing({ code }) {
  return request("/api/androidtv/pair-finish", { method: "POST", body: { code } });
}

export function cancelTvPairing() {
  return request("/api/androidtv/pair-cancel", { method: "POST", body: {} });
}

export function forgetTv({ id }) {
  return request("/api/androidtv/forget", { method: "POST", body: { id } });
}

/** How a network TV switches inputs: codex_androidtv's profile for it ({profile: text|null}). */
export function getTvInputs(id) {
  return request(`/api/androidtv/inputs?device=${encodeURIComponent(id)}`);
}

/** Save a network TV's input profile (text; "" goes back to the built-in behaviour). */
export function saveTvInputs(id, profile) {
  return request("/api/androidtv/inputs", { method: "POST", body: { device: id, profile } });
}

/** Send one input target to a TV now, unsaved (the Settings page's Try). */
export function tryTvInput(body) {
  return request("/api/androidtv/try", { method: "POST", body });
}

/** The brand presets file (androidtv-input-presets.json), as the hub has it. */
export function getTvInputPresets() {
  return request("/api/androidtv/input-presets");
}

/** The hub's whole set of network TV devices (codexactivity CommitAndroidTvDevices). */
export function saveAndroidTvDevices({ devices, dryRun = false }) {
  return request("/api/androidtv/devices", { method: "POST", body: { devices, dryRun } });
}

/* -- Amazon Fire TVs (com.melodious.firetv plugin, proxied by codex_webui) -- */

export function getFireTvStatus() {
  return request("/api/firetv/status");
}

export function discoverFireTvs() {
  return request("/api/firetv/discover");
}

export function startFireTvPairing({ host, name }) {
  return request("/api/firetv/pair-start", { method: "POST", body: { host, name } });
}

export function getFireTvPairing() {
  return request("/api/firetv/pair-status");
}

export function cancelFireTvPairing() {
  return request("/api/firetv/pair-cancel", { method: "POST", body: {} });
}

export function forgetFireTv({ id }) {
  return request("/api/firetv/forget", { method: "POST", body: { id } });
}

/** The hub's whole set of Fire TV devices (codexactivity CommitFireTvDevices). */
export function saveFireTvDevices({ devices, dryRun = false }) {
  return request("/api/firetv/devices", { method: "POST", body: { devices, dryRun } });
}

/* -- Sonos speakers (com.melodious.sonos plugin, proxied by codex_webui) ------ */

export function getSonosStatus() {
  return request("/api/sonos/status");
}

export function discoverSonosSpeakers() {
  return request("/api/sonos/discover");
}

export function startSonosPairing(body) {
  return request("/api/sonos/pair-start", { method: "POST", body });
}

export function getSonosPairStatus() {
  return request("/api/sonos/pair-status");
}

export function cancelSonosPairing() {
  return request("/api/sonos/pair-cancel", { method: "POST", body: {} });
}

export function refreshSonosFavourites({ id }) {
  return request("/api/sonos/refresh", { method: "POST", body: { id } });
}

export function forgetSonos({ id }) {
  return request("/api/sonos/forget", { method: "POST", body: { id } });
}

/** The hub's whole set of Sonos speakers (codexactivity CommitSonosDevices). */
export function saveSonosDevices({ devices, dryRun = false }) {
  return request("/api/sonos/devices", { method: "POST", body: { devices, dryRun } });
}

/* -- Enigma2 receivers (com.melodious.enigma2 plugin, proxied by codex_webui) -- */

export function getEnigma2Status() {
  return request("/api/enigma2/status");
}

export function discoverEnigma2Receivers() {
  return request("/api/enigma2/discover");
}

export function startEnigma2Pairing({ host, port, https, username, password, name }) {
  return request("/api/enigma2/pair-start", { method: "POST", body: { host, port, https, username, password, name } });
}

export function getEnigma2Pairing() {
  return request("/api/enigma2/pair-status");
}

export function cancelEnigma2Pairing() {
  return request("/api/enigma2/pair-cancel", { method: "POST", body: {} });
}

export function forgetEnigma2Receiver({ id }) {
  return request("/api/enigma2/forget", { method: "POST", body: { id } });
}

/** The hub's whole set of Enigma2 receiver devices (codexactivity CommitEnigma2Devices). */
export function saveEnigma2Devices({ devices, dryRun = false }) {
  return request("/api/enigma2/devices", { method: "POST", body: { devices, dryRun } });
}

/* -- Denon / Marantz receivers and HEOS players (com.melodious.denon) -- */

export function getDenonStatus() {
  return request("/api/denon/status");
}

export function discoverDenon() {
  return request("/api/denon/discover");
}

export function discoverDenonStatus() {
  return request("/api/denon/discover-status");
}

export function startDenonPairing({ typeId, host, name, pid }) {
  return request("/api/denon/pair-start", { method: "POST", body: { typeId, host, name, pid } });
}

export function getDenonPairing() {
  return request("/api/denon/pair-status");
}

export function cancelDenonPairing() {
  return request("/api/denon/pair-cancel", { method: "POST", body: {} });
}

export function forgetDenon({ id }) {
  return request("/api/denon/forget", { method: "POST", body: { id } });
}

export function refreshDenon({ id }) {
  return request("/api/denon/refresh", { method: "POST", body: { id } });
}

/** The hub's whole set of Denon/Marantz receivers (CommitDenonDevices). */
export function saveDenonDevices({ devices, dryRun = false }) {
  return request("/api/denon/devices", { method: "POST", body: { devices, dryRun } });
}

/** The hub's whole set of HEOS players (CommitHeosDevices). */
export function saveHeosDevices({ devices, dryRun = false }) {
  return request("/api/denon/heos-devices", { method: "POST", body: { devices, dryRun } });
}

/* -- Xbox consoles (com.melodious.xbox plugin, proxied by codex_webui) ----- */

export function getXboxStatus() {
  return request("/api/xbox/status");
}

export function discoverXboxConsoles() {
  return request("/api/xbox/discover");
}

export function startXboxPairing({ host, name }) {
  return request("/api/xbox/pair-start", { method: "POST", body: { host, name } });
}

export function getXboxPairing() {
  return request("/api/xbox/pair-status");
}

export function cancelXboxPairing() {
  return request("/api/xbox/pair-cancel", { method: "POST", body: {} });
}

export function forgetXbox({ id }) {
  return request("/api/xbox/forget", { method: "POST", body: { id } });
}

/** The hub's whole set of Xbox devices (codexactivity CommitXboxDevices). */
export function saveXboxDevices({ devices, dryRun = false }) {
  return request("/api/xbox/devices", { method: "POST", body: { devices, dryRun } });
}

/* -- Sony Bravia TVs (com.melodious.sony plugin, proxied by codex_webui) ---- */

export function getSonyStatus() {
  return request("/api/sony/status");
}

export function discoverSonys() {
  return request("/api/sony/discover");
}

export function startSonyPairing(body) {
  return request("/api/sony/pair-start", { method: "POST", body });
}

export function getSonyPairStatus() {
  return request("/api/sony/pair-status");
}

export function cancelSonyPairing() {
  return request("/api/sony/pair-cancel", { method: "POST", body: {} });
}

export function refreshSonyTv({ id }) {
  return request("/api/sony/refresh", { method: "POST", body: { id } });
}

export function forgetSony({ id }) {
  return request("/api/sony/forget", { method: "POST", body: { id } });
}

/** The hub's whole set of Sony Bravia TVs (codexactivity CommitSonyDevices). */
export function saveSonyDevices({ devices, dryRun = false }) {
  return request("/api/sony/devices", { method: "POST", body: { devices, dryRun } });
}

/** The hub's whole set of Nintendo Switch 2 wake devices (codexactivity CommitSwitch2Devices). */
export function saveSwitch2Devices({ devices, dryRun = false }) {
  return request("/api/switch2/devices", { method: "POST", body: { devices, dryRun } });
}

/** The hub's whole set of Wake on LAN targets (codexactivity CommitWolDevices). */
export function saveWolDevices({ devices, dryRun = false }) {
  return request("/api/wol/devices", { method: "POST", body: { devices, dryRun } });
}

/* -- native LG webOS TVs (codex_webos, proxied by codex_webui) -------------- */

export function getWebOsStatus() {
  return request("/api/webos/status");
}

export function saveWebOsTv(body) {
  return request("/api/webos/save", { method: "POST", body });
}

export function startWebOsPairing(body) {
  return request("/api/webos/pair-start", { method: "POST", body });
}

export function getWebOsPairStatus() {
  return request("/api/webos/pair-status");
}

export function cancelWebOsPairing() {
  return request("/api/webos/pair-cancel", { method: "POST", body: {} });
}

export function refreshWebOsTv({ id }) {
  return request("/api/webos/refresh", { method: "POST", body: { id } });
}

export function forgetWebOsTv({ id }) {
  return request("/api/webos/forget", { method: "POST", body: { id } });
}

export function sendWebOsCommand({ device, command }) {
  return request("/api/webos/cmd", { method: "POST", body: { device, command } });
}

/** The hub's whole set of native LG webOS TV devices (codexactivity CommitWebOsDevices). */
export function saveWebOsDevices({ devices, dryRun = false }) {
  return request("/api/webos/devices", { method: "POST", body: { devices, dryRun } });
}

/* -- Rokus (com.melodious.roku plugin, proxied by codex_webui) ---------------- */

export function getRokuStatus() {
  return request("/api/roku/status");
}

export function discoverRokus() {
  return request("/api/roku/discover");
}

export function startRokuPairing(body) {
  return request("/api/roku/pair-start", { method: "POST", body });
}

export function getRokuPairStatus() {
  return request("/api/roku/pair-status");
}

export function cancelRokuPairing() {
  return request("/api/roku/pair-cancel", { method: "POST", body: {} });
}

export function refreshRokuApps({ id }) {
  return request("/api/roku/refresh", { method: "POST", body: { id } });
}

export function forgetRoku({ id }) {
  return request("/api/roku/forget", { method: "POST", body: { id } });
}

/** The hub's whole set of Roku devices (codexactivity CommitRokuDevices). */
export function saveRokuDevices({ devices, dryRun = false }) {
  return request("/api/roku/devices", { method: "POST", body: { devices, dryRun } });
}

/* -- Samsung Tizen TVs (com.melodious.samsung plugin, proxied by codex_webui) - */

export function getSamsungStatus() {
  return request("/api/samsung/status");
}

export function saveSamsungTv(body) {
  return request("/api/samsung/save", { method: "POST", body });
}

export function startSamsungPairing(body) {
  return request("/api/samsung/pair-start", { method: "POST", body });
}

export function getSamsungPairStatus() {
  return request("/api/samsung/pair-status");
}

export function cancelSamsungPairing() {
  return request("/api/samsung/pair-cancel", { method: "POST", body: {} });
}

export function submitSamsungPairing(body) {
  return request("/api/samsung/pair-submit", { method: "POST", body });
}

export function refreshSamsungTv({ id }) {
  return request("/api/samsung/refresh", { method: "POST", body: { id } });
}

export function forgetSamsungTv({ id }) {
  return request("/api/samsung/forget", { method: "POST", body: { id } });
}

export function sendSamsungCommand({ device, command }) {
  return request("/api/samsung/cmd", { method: "POST", body: { device, command } });
}

export function getSimEvents() {
  return request(["/api", "sim", "events"].join("/"));
}

/** Home-control devices added in the Logitech app (#352). They live in the
    hub's AutomationConfig.json, not in DeviceList; each carries `alsoClears`,
    what a removal would clear. */
export function getHomeControlDevices() {
  return request("/api/home-control/devices");
}

/** Remove one of those devices and every reference to it. */
export function removeHomeControlDevice({ deviceId, dryRun = false }) {
  return request("/api/home-control/remove", { method: "POST", body: { deviceId, dryRun } });
}

/** Add a removed home-control device back (#504). */
export function restoreHomeControlDevice({ deviceId }) {
  return request("/api/home-control/restore", { method: "POST", body: { deviceId } });
}

/* ------------------------------------------------------------------ *
 *  Setup-page transport: JSON, text, and form-urlencoded HTML probes.
 *  Pure data shaping (form serialization, HTML parsing) lives in
 *  setup-parsers.js; this module only owns the network layer.
 * ------------------------------------------------------------------ */

export { serializeForm };

async function fetchSafe(path, options) {
  try {
    return await fetch(path, options);
  } catch (_) {
    throw new ApiError("Sim server not reachable", 0);
  }
}

export async function getJson(path, { authorization } = {}) {
  const headers = {};
  if (authorization) headers.Authorization = authorization;
  const response = await fetchSafe(path, { method: "GET", cache: "no-store", headers });
  const raw = await response.text();
  if (!response.ok) {
    let message = `HTTP ${response.status}`;
    try {
      const json = JSON.parse(raw);
      message = json.error || json.message || message;
    } catch (_) {}
    throw new ApiError(message, response.status);
  }
  try {
    return JSON.parse(raw);
  } catch (_) {
    throw new ApiError(`Expected JSON but received: ${raw.slice(0, 80)}`, response.status);
  }
}

export async function getText(path, { authorization } = {}) {
  const headers = {};
  if (authorization) headers.Authorization = authorization;
  const response = await fetchSafe(path, { method: "GET", cache: "no-store", headers });
  const text = await response.text();
  if (!response.ok) {
    throw new ApiError(text.slice(0, 120) || `HTTP ${response.status}`, response.status);
  }
  return text;
}

export async function postApiForm(path, fields, { authorization } = {}) {
  const headers = { "Content-Type": "application/x-www-form-urlencoded" };
  if (authorization) headers.Authorization = authorization;
  const response = await fetchSafe(path, {
    method: "POST",
    cache: "no-store",
    headers,
    body: serializeForm(fields).toString(),
  });
  const raw = await response.text();
  let json = null;
  if (raw) {
    try { json = JSON.parse(raw); } catch (_) {}
  }
  if (!response.ok || (json && json.ok === false)) {
    const message = (json && (json.error || json.message)) || raw.slice(0, 120) || `HTTP ${response.status}`;
    throw new ApiError(message, response.status);
  }
  return json ?? { ok: true };
}

/** POST form-urlencoded to a legacy hub mutation route (e.g. /system, /mqtt).
    Only response.ok (HTTP 2xx) counts as success; the compact result HTML's
    <div class='msg'> is extracted for the caller. Errors are honest —
    never "sim offline" for an HTTP failure.
    Optional authorization is for post-enable probes / disable-after-lock
    (explicit Basic header — never the browser's credential cache). */
export async function postHubForm(path, fields, { authorization } = {}) {
  const headers = { "Content-Type": "application/x-www-form-urlencoded" };
  if (authorization) headers.Authorization = authorization;
  const response = await fetchSafe(path, {
    method: "POST",
    cache: "no-store",
    headers,
    body: serializeForm(fields).toString(),
  });
  const html = await response.text();
  if (!response.ok) {
    const msg = extractMsgDiv(html);
    throw new ApiError(msg || `HTTP ${response.status}`, response.status);
  }
  return { ok: true, html, msg: extractMsgDiv(html) };
}

/** GET probe with an explicit Basic Authorization header.
    Used only to verify credentials just written — never stores them. */
export async function probeBasicAuth(path, authorization) {
  const response = await fetchSafe(path, {
    method: "GET",
    cache: "no-store",
    headers: authorization ? { Authorization: authorization } : {},
  });
  const text = await response.text();
  return { ok: response.ok, status: response.status, text };
}
