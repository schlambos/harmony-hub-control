/* Gateway transport for the Melodious web app, served at js/api.js in
   place of the hub transport (tools/webui-sim/public/js/api.js).

   It exports every name the hub transport exports, so the unchanged views
   link against it. The control calls go over the page's one gateway
   WebSocket (gateway/runtime.js) as gateway operations
   (web-gateway/ARCHITECTURE.md, "Browser contract"):

     irSend (no status)         -> command.send       one press and release
     irSend status "press"      -> hold.start         holdable commands only
     irSend status "hold"       -> hold.renew
     irSend status "release"    -> hold.release       same holdId, even before
                                                      the start was answered
     runActivity / powerOff     -> activity.start     ("-1" turns everything off)
     getState                   -> state.get          answered from the gateway's memory

   A command the catalog marks not holdable is sent once with command.send
   when its key is held: holding it never streams repeats.

   Everything else (setup, learning, saving, pairing, network and Bluetooth
   settings) is not available through the gateway: those calls reject with
   an ApiError saying so, without any request. Nothing is retried or queued
   here. */

import { CONTROL_OPS, GatewayError } from "./gateway/client.js";
import { gateway } from "./gateway/runtime.js";

export class ApiError extends Error {
  // data: details of the refusal ({ code, outcome, restricted, … }).
  constructor(message, status, data = null) {
    super(message);
    this.name = "ApiError";
    this.status = status;
    this.data = data;
  }
}

export const UNAVAILABLE = "Not available through the web gateway";
const NOT_AVAILABLE_STATUS = 501;

function unavailable() {
  return Promise.reject(new ApiError(UNAVAILABLE, NOT_AVAILABLE_STATUS, { code: "not_available" }));
}

const BUSY_REASONS = {
  client_limit: "too many commands are still waiting; not sent",
  queue_full: "the gateway is busy; not sent",
  activity_switching: "an activity is switching; not sent",
  hub_switching: "the hub is switching activities; not sent",
};

const UNSUPPORTED_REASONS = {
  bluetooth_preconnect_required: "Bluetooth devices can't be controlled through the web gateway yet",
  unknown_transport: "this device's connection type can't be controlled through the web gateway",
  invalid_transport: "the hub's setup gives this device no valid connection type",
  command_transport_unknown: "the hub's setup doesn't say whether this command goes over Bluetooth, which the web gateway can't send yet",
  sequence_not_supported: "sequences can't be run through the web gateway",
};

/* The hub's engine answered and refused. Its code and message are always
   shown; a pairing hint (needsPairing, which the gateway derives from the
   same engine answer as upstream PR #290 does) says what to do. Pairing is
   done in the hub's own web app: the gateway has no pairing page.
   Engine codes with a plainer sentence (PR #290 send-problem-model.js):
   560 the setup isn't loaded, 566 no such command. */
function describeEngineRefusal(f) {
  const code = Number.isInteger(f.engineCode) ? ` (engine code ${f.engineCode})` : "";
  const said = f.engineMessage ? `: ${f.engineMessage}` : "";
  switch (f.needsPairing?.reason) {
    case "ip-reauth":
      return `the device no longer accepts commands from this hub and needs to be paired with it again in the hub's own web app${code}`;
    case "bt-not-connected":
      return `the device isn't connected to the hub over Bluetooth; check that it's on and in range, or pair it again in the hub's own web app${code}`;
    default:
      break;
  }
  if (f.engineCode === 560) return `the hub is still loading its setup; try again in a moment${code}`;
  if (f.engineCode === 566) return `the hub has no such command for this device${code}`;
  return `the hub refused it${said}${code}`;
}

/** The text a refusal shows in the snackbar and the status line. */
export function describeGatewayError(error) {
  const code = error?.code ?? "error";
  const f = error?.fields ?? {};
  switch (code) {
    case "offline":
      return "not connected to the gateway; not sent";
    case "connection_lost":
      return f.outcome === "unknown"
        ? "the connection to the gateway dropped; it may have been sent"
        : "the connection to the gateway dropped";
    case "timeout":
      return f.outcome === "unknown" ? "no answer in time; it may have been sent" : "no answer in time";
    case "busy":
      return BUSY_REASONS[f.reason] ?? "busy; not sent";
    case "rate_limited":
      return "too many presses at once; not sent";
    case "expired":
      return "not sent: the hub was too slow to take it";
    case "cancelled":
      return f.reason === "power_off" ? "not sent: everything is being turned off" : "not sent: the key was let go first";
    case "hub_offline":
      return "the hub isn't connected; not sent";
    case "hub_disconnected":
      return f.outcome === "unknown"
        ? "the hub connection dropped; it may have been sent"
        : "not sent: the hub connection dropped";
    case "config_unavailable":
      return "the hub's setup isn't loaded yet; not sent";
    case "unsupported":
      return UNSUPPORTED_REASONS[f.reason] ?? "not available through the web gateway";
    case "unknown_device":
      return "this device is no longer on the hub";
    case "unknown_command":
      return "this command is no longer on the device";
    case "unknown_activity":
      return "this activity is no longer on the hub";
    case "not_holdable":
      return "this command can't be held";
    case "already_in_progress":
      return f.reason === "power_off_pending" ? "everything is already being turned off; not sent again" : "it is already being started";
    case "engine_error":
      return describeEngineRefusal(f);
    case "restricted":
      return "the hub refused it (time restrictions)";
    case "shutdown":
      return "the gateway is shutting down; not sent";
    default:
      return error?.message || "the gateway refused it";
  }
}

function asApiError(error) {
  if (error instanceof ApiError) return error;
  if (error instanceof GatewayError) {
    const transport = error.code === "offline" || error.code === "connection_lost" || error.code === "timeout";
    return new ApiError(describeGatewayError(error), transport ? 0 : 409, {
      ...error.fields,
      code: error.code,
      outcome: error.outcome,
      restricted: error.code === "restricted",
    });
  }
  return new ApiError(error?.message || "the gateway refused it", 0, { code: "error" });
}

function call(op, args) {
  return gateway.request(op, args).catch((error) => {
    throw asApiError(error);
  });
}

/* -- the catalog the page holds (state.js keeps it current) ------------------- */

let catalogDevices = new Map();

/** state.js hands each new catalog over, so a refusal needs no round trip.
    null retires the previous one: until the next catalog every device is
    unknown here, so nothing is sent with an old gateway's command mapping. */
export function useCatalog(catalog) {
  catalogDevices = new Map((catalog?.devices ?? []).map((d) => [String(d.id), d]));
}

function lookup(deviceId, command) {
  const device = catalogDevices.get(String(deviceId));
  if (!device) return { refusal: new ApiError(describeGatewayError({ code: "unknown_device" }), 409, { code: "unknown_device" }) };
  const info = (device.commands ?? []).find((c) => c.name === command);
  // Each command says whether the gateway can send it (its own transport:
  // a mixed IR and Bluetooth device keeps its IR commands).
  const supported = info ? info.supported !== false : device.supported;
  if (!supported) {
    const reason = info ? info.unsupportedReason : device.unsupportedReason;
    return {
      refusal: new ApiError(describeGatewayError({ code: "unsupported", fields: { reason } }), 409, { code: "unsupported", reason }),
    };
  }
  if (!info) return { refusal: new ApiError(describeGatewayError({ code: "unknown_command" }), 409, { code: "unknown_command" }) };
  return { info };
}

/* -- control -------------------------------------------------------------------- */

// Holds whose command can't be held: sent once as a tap; renew and release stay local.
const tapOnly = new Set();

// `status` and `holdId` are for hold-to-repeat only (views/key-repeat.js).
export function irSend({ deviceId, command, status, holdId }) {
  const id = String(deviceId ?? "");
  const name = String(command ?? "");
  if (status === "hold" || status === "release") {
    if (tapOnly.has(holdId)) {
      if (status === "release") tapOnly.delete(holdId);
      return Promise.resolve({ ok: true });
    }
    return call(status === "hold" ? "hold.renew" : "hold.release", { holdId: String(holdId) });
  }
  const { info, refusal } = lookup(id, name);
  if (refusal) return Promise.reject(refusal);
  if (status === "press" && info.holdable) {
    return call("hold.start", { holdId: String(holdId), deviceId: id, command: name });
  }
  if (status === "press") tapOnly.add(holdId);
  return call("command.send", { deviceId: id, command: name }).catch((error) => {
    tapOnly.delete(holdId);
    throw error;
  });
}

export function runActivity(activityId) {
  return call("activity.start", { activityId: String(activityId) });
}

export function powerOff() {
  return runActivity(-1);
}

export function getState() {
  return call("state.get", {});
}

/** The explicit, single-flight catalog reload (config.reload). */
export function reloadCatalog() {
  return call("config.reload", {});
}

export { CONTROL_OPS };

/* -- not available through the gateway ------------------------------------------- */

// getConfig: the views read the setup from state.js; a direct read of the
// hub's configuration (only the setup editors use it) isn't offered.
export const getConfig = unavailable;
export const getStateDigest = unavailable;
export const getHaState = unavailable;
export const saveActivity = unavailable;
export const getActivityRestrictions = unavailable;
export const saveActivityRestrictions = unavailable;
export const saveDeviceSettings = unavailable;
export const saveDeviceScreen = unavailable;
export const getRemotes = unavailable;
export const pairRemote = unavailable;
export const unpairRemote = unavailable;
export const getRemoteBackground = unavailable;
export const setRemoteBackground = unavailable;
export const getMultiRemote = unavailable;
export const setMultiRemote = unavailable;
export const getUsbEth = unavailable;
export const setUsbEth = unavailable;
export const getNetworkOverview = unavailable;
export const importCatalog = unavailable;
export const getAndroidTvStatus = unavailable;
export const discoverTvs = unavailable;
export const startTvPairing = unavailable;
export const getTvPairing = unavailable;
export const finishTvPairing = unavailable;
export const cancelTvPairing = unavailable;
export const forgetTv = unavailable;
export const getTvInputs = unavailable;
export const saveTvInputs = unavailable;
export const tryTvInput = unavailable;
export const getTvInputPresets = unavailable;
export const saveAndroidTvDevices = unavailable;
export const saveSwitch2Devices = unavailable;
export const getWebOsStatus = unavailable;
export const saveWebOsTv = unavailable;
export const startWebOsPairing = unavailable;
export const getWebOsPairStatus = unavailable;
export const cancelWebOsPairing = unavailable;
export const refreshWebOsTv = unavailable;
export const forgetWebOsTv = unavailable;
export const sendWebOsCommand = unavailable;
export const saveWebOsDevices = unavailable;
export const getSimEvents = unavailable;
export const getJson = unavailable;
export const getText = unavailable;
export const postApiForm = unavailable;
export const postHubForm = unavailable;
export const probeBasicAuth = unavailable;

/** The hub transport re-exports its form helper; nothing here posts forms. */
export function serializeForm() {
  throw new ApiError(UNAVAILABLE, NOT_AVAILABLE_STATUS, { code: "not_available" });
}
