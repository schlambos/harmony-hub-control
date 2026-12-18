/* Pure display/state helpers for generic plugin radio and pairing UI. */
export const RADIO_NOTICE = "Uses the hub's Bluetooth radio";

export function usesRadio(manifest) {
  const capabilities = Array.isArray(manifest) ? manifest : manifest?.capabilities;
  return Array.isArray(capabilities) && capabilities.includes("radio");
}

export function pairingInstruction(type) {
  return type?.pairing?.instruction ||
    "Put the device in pairing mode, then choose Find device.";
}

export function pairingView(reply) {
  const result = reply?.result ?? reply ?? {};
  const rawState = result.state || "idle";
  const state = rawState === "paired" ? "success" : rawState === "failed" ? "error" : rawState;
  const messages = {
    idle: "",
    searching: "Searching for the console…",
    connecting: "Console found. Pairing…",
    pairing: "Console found. Pairing…",
    saving: "Saving the pairing on the hub…",
    success: "Paired. Review the settings, then add the device.",
    error: "",
  };
  const error = typeof result.error === "string" ? result.error :
    result.error?.message || "";
  return {
    state,
    sessionId: result.sessionId || "",
    deviceId: result.deviceId || "",
    message: state === "error" ? (error || "Pairing failed. Try again.") : (messages[state] || messages.idle),
    done: state === "success" || state === "error",
    ok: state === "success",
    values: result.settings?.values || result.values || {},
  };
}
