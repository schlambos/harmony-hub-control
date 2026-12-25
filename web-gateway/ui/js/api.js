/* Gateway transport for the Melodious web app, served at js/api.js in
   place of the hub transport (tools/webui-sim/public/js/api.js).

   It exports every name the hub transport exports, so the unchanged views
   link against it. The control calls go over the page's one gateway
   WebSocket (gateway/runtime.js) as gateway operations
   (web-gateway/ARCHITECTURE.md, "Browser contract"):

     irSend (no status)         -> command.send       one press and release
     irSend status "press"      -> command.send       a repeat key's gesture starts
                                                      with one discrete tap
     irSend status "hold"       -> hold.start         the first one of a gesture (still
                                                      held past the repeat threshold;
                                                      holdable commands only)
                                -> hold.renew         every later one
     irSend status "release"    -> hold.release       only if hold.start was issued (same
                                                      holdId, even before it was answered);
                                                      letting go of a tap sends nothing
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
    // engineCode and needsPairing are worded into the message above. They are
    // not handed on under those names: the hub version's views read them as
    // the hub's HTTP send-failure contract (views/send-problem-model.js,
    // upstream #315) and would replace this wording with the hub's own,
    // including a "Pair now" for which the gateway has no page.
    const { engineCode, needsPairing, ...fields } = error.fields ?? {};
    return new ApiError(describeGatewayError(error), transport ? 0 : 409, {
      ...fields,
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

/* Hold-to-repeat gestures (views/key-repeat.js), by holdId. The key's
   statuses map onto gateway operations by the gesture's phase:

     "tap"    after "press": the one discrete command.send went out. A
              "release" now sends nothing. The first "hold" (the key is
              still held past the repeat threshold) issues hold.start
              and moves to "held".
     "held"   hold.start was issued: "hold" renews it (hold.renew) and
              "release" sends hold.release, also before hold.start's answer.
     "local"  nothing to hold or release on the gateway: a command the
              catalog marks not holdable (it is only ever sent once), or a
              tap or hold.start that was refused. "hold" and "release" stay
              in the page.

   "release" retires the entry, so a late "hold" for a gesture that has
   been let go is answered here and can't start a hold. */
const gestures = new Map(); // holdId -> "tap" | "held" | "local"
/** Gestures remembered at once; each is retired by its release, so this is a backstop only. */
const MAX_GESTURES = 64;

function remember(holdId, phase) {
  if (gestures.size >= MAX_GESTURES) {
    const oldest = [...gestures].find(([, p]) => p !== "held") ?? [...gestures][0];
    gestures.delete(oldest[0]);
  }
  gestures.set(holdId, phase);
}

function gesture(status, holdId, id, name) {
  const phase = gestures.get(holdId);
  if (status === "release") {
    gestures.delete(holdId);
    return phase === "held" ? call("hold.release", { holdId }) : Promise.resolve({ released: false });
  }
  if (status === "hold") {
    if (phase === "held") return call("hold.renew", { holdId });
    // Not holdable, refused, already let go or never pressed: nothing to start.
    if (phase !== "tap") return Promise.resolve({ ok: true });
    const { info, refusal } = lookup(id, name);
    if (refusal || !info.holdable) {
      gestures.set(holdId, "local");
      return refusal ? Promise.reject(refusal) : Promise.resolve({ ok: true });
    }
    gestures.set(holdId, "held");
    return call("hold.start", { holdId, deviceId: id, command: name }).catch((error) => {
      // Refused outright: no hold exists, so its release stays local. With an
      // unknown outcome the hold may run, and the release still goes out.
      const unknown = error?.data?.outcome === "unknown" || error?.data?.code === "timeout";
      if (!unknown && gestures.get(holdId) === "held") gestures.set(holdId, "local");
      throw error;
    });
  }
  // "press": the gesture's one discrete command.
  if (phase !== undefined) {
    return Promise.reject(new ApiError("this key press is already running", 409, { code: "hold_id_reused" }));
  }
  const { info, refusal } = lookup(id, name);
  if (refusal) return Promise.reject(refusal);
  remember(holdId, info.holdable ? "tap" : "local");
  return call("command.send", { deviceId: id, command: name }).catch((error) => {
    // A refused or unknown tap is never promoted.
    if (gestures.get(holdId) === "tap") gestures.set(holdId, "local");
    throw error;
  });
}

/** Gestures api.js still tracks (for tests: every gesture is retired by its release). */
export function trackedGestureCount() {
  return gestures.size;
}

// `status` and `holdId` are for hold-to-repeat only (views/key-repeat.js).
export function irSend({ deviceId, command, status, holdId }) {
  const id = String(deviceId ?? "");
  const name = String(command ?? "");
  if (status === "press" || status === "hold" || status === "release") return gesture(status, String(holdId), id, name);
  const { refusal } = lookup(id, name);
  if (refusal) return Promise.reject(refusal);
  return call("command.send", { deviceId: id, command: name });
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
export const getDeviceState = unavailable;
export const setDeviceState = unavailable;
export const saveActivity = unavailable;
export const getActivityRestrictions = unavailable;
export const saveActivityRestrictions = unavailable;
export const saveDeviceSettings = unavailable;
export const saveDeviceScreen = unavailable;
export const saveDeviceKeys = unavailable;
export const saveDeviceScreenRows = unavailable;
export const getHomeControlDevices = unavailable;
export const removeHomeControlDevice = unavailable;
export const restoreHomeControlDevice = unavailable;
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
export const getFireTvStatus = unavailable;
export const discoverFireTvs = unavailable;
export const startFireTvPairing = unavailable;
export const getFireTvPairing = unavailable;
export const cancelFireTvPairing = unavailable;
export const forgetFireTv = unavailable;
export const saveFireTvDevices = unavailable;
export const getSonosStatus = unavailable;
export const discoverSonosSpeakers = unavailable;
export const startSonosPairing = unavailable;
export const getSonosPairStatus = unavailable;
export const cancelSonosPairing = unavailable;
export const refreshSonosFavourites = unavailable;
export const forgetSonos = unavailable;
export const saveSonosDevices = unavailable;
export const getDenonStatus = unavailable;
export const discoverDenon = unavailable;
export const discoverDenonStatus = unavailable;
export const startDenonPairing = unavailable;
export const getDenonPairing = unavailable;
export const cancelDenonPairing = unavailable;
export const forgetDenon = unavailable;
export const refreshDenon = unavailable;
export const saveDenonDevices = unavailable;
export const saveHeosDevices = unavailable;
export const getSamsungStatus = unavailable;
export const saveSamsungTv = unavailable;
export const startSamsungPairing = unavailable;
export const getSamsungPairStatus = unavailable;
export const cancelSamsungPairing = unavailable;
export const submitSamsungPairing = unavailable;
export const refreshSamsungTv = unavailable;
export const forgetSamsungTv = unavailable;
export const sendSamsungCommand = unavailable;
export const getPlugins = unavailable;
export const getPluginHealth = unavailable;
export const uploadPlugin = unavailable;
export const changePlugin = unavailable;
export const getPluginDevices = unavailable;
export const savePluginDevice = unavailable;
export const getSonyStatus = unavailable;
export const discoverSonys = unavailable;
export const startSonyPairing = unavailable;
export const getSonyPairStatus = unavailable;
export const cancelSonyPairing = unavailable;
export const refreshSonyTv = unavailable;
export const forgetSony = unavailable;
export const saveSonyDevices = unavailable;
export const startPluginPairing = unavailable;
export const getPluginPairing = unavailable;
export const submitPluginPairing = unavailable;
export const cancelPluginPairing = unavailable;
export const getXboxStatus = unavailable;
export const discoverXboxConsoles = unavailable;
export const startXboxPairing = unavailable;
export const getXboxPairing = unavailable;
export const cancelXboxPairing = unavailable;
export const forgetXbox = unavailable;
export const saveXboxDevices = unavailable;
export const getRokuStatus = unavailable;
export const discoverRokus = unavailable;
export const startRokuPairing = unavailable;
export const getRokuPairStatus = unavailable;
export const cancelRokuPairing = unavailable;
export const refreshRokuApps = unavailable;
export const forgetRoku = unavailable;
export const saveRokuDevices = unavailable;
export const saveSwitch2Devices = unavailable;
export const saveWolDevices = unavailable;
export const getEnigma2Status = unavailable;
export const discoverEnigma2Receivers = unavailable;
export const startEnigma2Pairing = unavailable;
export const getEnigma2Pairing = unavailable;
export const cancelEnigma2Pairing = unavailable;
export const forgetEnigma2Receiver = unavailable;
export const saveEnigma2Devices = unavailable;
export const getWebOsStatus = unavailable;
export const saveWebOsTv = unavailable;
export const startWebOsPairing = unavailable;
export const getWebOsPairStatus = unavailable;
export const cancelWebOsPairing = unavailable;
export const refreshWebOsTv = unavailable;
export const forgetWebOsTv = unavailable;
export const sendWebOsCommand = unavailable;
export const saveWebOsDevices = unavailable;
export const getConfigReady = unavailable;
export const getPairing = unavailable;
export const findPairingHost = unavailable;
export const startPairing = unavailable;
export const finishPairing = unavailable;
export const cancelPairing = unavailable;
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

/** The hub transport's page-exit cancel sends a keepalive request and returns
    nothing; no pairing is ever started here, so there is nothing to cancel. */
export function cancelPairingOnExit() {}
