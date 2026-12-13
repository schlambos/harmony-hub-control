/* Samsung Tizen TVs (com.melodious.samsung plugin): pure data, validation,
   and status helpers, importable under node:test without DOM dependencies.

   A Samsung TV is a TransportType 64 hub device the generic plugin writer
   projects from the plugin manifest:
     - AutoDetectedDevice.Id starts with "melodious-plugin-com.melodious.samsung:"
     - Tokens.Parameters carries {d} (the worker's "samsung<hex>" id, which is
       also the plugin deviceId) and {pluginRevision}.
   The TV's address/MAC live in the worker (read back via /api/samsung/status)
   and in the plugin device settings; pairing tokens never leave the worker. */

export const SAMSUNG_TAG = "melodious-plugin-com.melodious.samsung";
export const SAMSUNG_PLUGIN_ID = "com.melodious.samsung";

export function isSamsungEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(SAMSUNG_TAG);
}

export function isSamsungDevice(device) {
  return isSamsungEntry(device?.entry ?? device);
}

function tokenValue(entryOrDevice, key) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = Array.isArray(tokens) ? tokens.find((t) => t?.Key === key) : null;
  return typeof token?.Value === "string" ? token.Value : "";
}

/** The TV's worker id ("samsung<hex>"), or "". */
export function samsungIdOf(entryOrDevice) {
  return tokenValue(entryOrDevice, "{d}");
}

/** Strict IPv4 address normalization, or null. */
export function normalizeSamsungHost(text) {
  const raw = String(text ?? "").trim();
  const parts = raw.split(".");
  if (parts.length !== 4) return null;
  for (const p of parts) {
    if (!/^\d{1,3}$/.test(p) || Number(p) > 255) return null;
  }
  return parts.map(Number).join(".");
}

/** Optional 6-byte MAC address normalization (for Wake-on-LAN). */
export function normalizeSamsungMac(text) {
  const raw = String(text ?? "").trim();
  if (!raw) return { mac: "" };
  let hex = "";
  if (/^[0-9a-fA-F]{2}(:[0-9a-fA-F]{2}){5}$/.test(raw)) {
    hex = raw.replace(/:/g, "").toUpperCase();
  } else if (/^[0-9a-fA-F]{2}(-[0-9a-fA-F]{2}){5}$/.test(raw)) {
    hex = raw.replace(/-/g, "").toUpperCase();
  } else if (/^[0-9a-fA-F]{12}$/.test(raw)) {
    hex = raw.toUpperCase();
  } else {
    return { error: "TV MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33." };
  }
  if (hex === "000000000000" || hex === "FFFFFFFFFFFF") {
    return { error: "TV MAC address cannot be all zeros or all FF." };
  }
  const pairs = [];
  for (let i = 0; i < 12; i += 2) pairs.push(hex.slice(i, i + 2));
  return { mac: pairs.join(":") };
}

/** Hub device name check: 1-64 printable chars, no quotes or backslashes. */
export function samsungNameProblem(name) {
  const text = String(name ?? "").trim();
  if (!text) return "Give the Samsung TV a name.";
  if (text.length > 64) return "The name can have up to 64 characters.";
  if (/[\u0000-\u001f\u007f"\\]/.test(text)) return "The name can't contain quotes or backslashes.";
  return "";
}

/** Validate add/edit form fields; returns { spec } or { error, field }. */
export function validateSamsungForm({ name, host, mac = "" }) {
  const nameErr = samsungNameProblem(name);
  if (nameErr) return { error: nameErr, field: "name" };

  const cleanHost = normalizeSamsungHost(host);
  if (!cleanHost) return { error: "Enter the TV's IPv4 address, such as 192.168.1.40.", field: "host" };

  const macRes = normalizeSamsungMac(mac);
  if (macRes.error) return { error: macRes.error, field: "mac" };

  return {
    spec: {
      name: String(name).trim(),
      host: cleanHost,
      mac: macRes.mac,
    },
  };
}

const SAMSUNG_WAKE_COMMANDS = new Set(["poweron", "poweroff", "powertoggle", "PowerOn", "PowerOff", "PowerToggle"]);

/**
 * Why a command can't reach this Samsung TV right now, or "". Power commands
 * always go through: they wake the TV (Wake-on-LAN) or are harmless when off.
 */
export function samsungSendBlocker(tv, command) {
  if (!tv || tv.connected || SAMSUNG_WAKE_COMMANDS.has(command)) return "";
  if (!tv.paired) return "the TV isn't paired yet";
  return tv.power === "standby" ? "the TV is off (standby)" : "the TV is off or unreachable";
}

/** One-line status summary for a Samsung TV on its device page. */
export function samsungStatusText(tv, cfg = null) {
  const host = tv?.host || cfg?.host || "";
  const paired = Boolean(tv ? tv.paired : cfg?.paired);
  if (!paired) {
    return `Unpaired${host ? ` · ${host}` : ""} — open Edit details and tap Pair, then press Allow on the TV.`;
  }
  const ipNote = tv?.ipPaired === false || cfg?.ipPaired === false ? " · no IP Control (input keys still work)" : "";
  if (tv?.connected) {
    const vol = Number(tv.volume) >= 0 ? ` · Volume ${tv.volume}${tv.muted ? " (muted)" : ""}` : "";
    return `Paired · Connected${vol}${ipNote}${host ? ` · ${host}` : ""}`;
  }
  const why = tv?.error ? ` (${tv.error})` : "";
  const wake = (tv?.mac || cfg?.mac)
    ? "Power On wakes it via Wake-on-LAN."
    : "Add the TV's MAC address in Edit details for Wake-on-LAN Power On.";
  return `Paired · Off or unreachable${why}${host ? ` · ${host}` : ""}. ${wake}`;
}

/** Pairing progress copy for the worker's pair.status states (two Allow prompts). */
export function samsungPairStateText(state, name) {
  const label = name || "the TV";
  switch (state) {
    case "connecting":
      return `Connecting to ${label}…`;
    case "prompt_ip":
      return `Check ${label}'s screen and press Allow to turn on IP Control…`;
    case "prompt_ws":
      return `Check ${label}'s screen and press Allow to finish pairing…`;
    case "paired":
      return `Paired with ${label}.`;
    case "denied":
      return `Pairing was declined on ${label}. Tap Pair to try again.`;
    case "failed":
      return `Could not pair with ${label}.`;
    default:
      return "";
  }
}
