/* Roku players and Roku TVs (com.melodious.roku): pure data, validation, and
   status helpers, importable under node:test without DOM dependencies.

   A Melodious Roku is a TransportType 64 hub device owned by codexactivity's
   CommitRokuDevices writer:
     - AutoDetectedDevice.Id starts with "melodious-roku-"
     - Tokens.Parameters carries only {d} (the worker's "roku<hex>" id); the
       Roku's address, MAC and app list live in the plugin worker's vault,
       never in DeviceList.json. There are no pairing secrets to protect:
       the worker's only device-side gate is the Roku OS "Control by mobile
       apps" setting. */

export const ROKU_TAG = "melodious-roku-";

export function isRokuEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(ROKU_TAG);
}

export function isRokuDevice(device) {
  return isRokuEntry(device?.entry ?? device);
}

function tokenValue(entryOrDevice, key) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = Array.isArray(tokens) ? tokens.find((t) => t?.Key === key) : null;
  return typeof token?.Value === "string" ? token.Value : "";
}

/** The Roku's stable worker id ("roku<hex>"), or "". */
export function rokuIdOf(entryOrDevice) {
  return tokenValue(entryOrDevice, "{d}");
}

/** Stored Roku config from Device.Tokens.Parameters (address and apps live
 *  in the worker, so only the id and the hub device name are here). */
export function rokuConfigOf(entryOrDevice) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  return {
    entity: rokuIdOf(entry),
    name: String(entry?.Device?.Name ?? ""),
  };
}

/** Strict IPv4 address normalization, or null. */
export function normalizeRokuHost(text) {
  const raw = String(text ?? "").trim();
  const parts = raw.split(".");
  if (parts.length !== 4) return null;
  for (const p of parts) {
    if (!/^\d{1,3}$/.test(p) || Number(p) > 255) return null;
  }
  return parts.map(Number).join(".");
}

/** Optional 6-byte MAC address normalization (for Wake-on-LAN Power On). */
export function normalizeRokuMac(text) {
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
    return { error: "Roku MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33." };
  }
  if (hex === "000000000000" || hex === "FFFFFFFFFFFF") {
    return { error: "Roku MAC address cannot be all zeros or all FF." };
  }
  const pairs = [];
  for (let i = 0; i < 12; i += 2) pairs.push(hex.slice(i, i + 2));
  return { mac: pairs.join(":") };
}

/** Hub device name check: 1-64 printable chars, no quotes or backslashes. */
export function rokuNameProblem(name) {
  const text = String(name ?? "").trim();
  if (!text) return "Give the Roku a name.";
  if (text.length > 64) return "The name can have up to 64 characters.";
  if (/[\u0000-\u001f\u007f"\\]/.test(text)) return "The name can't contain quotes or backslashes.";
  return "";
}

/** Validate add/edit form fields; returns { spec } or { error, field }. */
export function validateRokuForm({ name, host, mac = "" }) {
  const nameErr = rokuNameProblem(name);
  if (nameErr) return { error: nameErr, field: "name" };

  const cleanHost = normalizeRokuHost(host);
  if (!cleanHost) return { error: "Enter the Roku's IPv4 address, such as 192.168.1.40.", field: "host" };

  const macRes = normalizeRokuMac(mac);
  if (macRes.error) return { error: macRes.error, field: "mac" };

  return {
    spec: {
      name: String(name).trim(),
      host: cleanHost,
      mac: macRes.mac,
    },
  };
}

/** Generate a fresh stable Roku id ("roku" + 8 hex chars) not in existingIds. */
export function makeRokuId(existingIds = new Set()) {
  const used = existingIds instanceof Set ? existingIds : new Set(existingIds);
  for (let i = 0; i < 64; i += 1) {
    const num = Math.floor(Math.random() * 0x100000000) >>> 0;
    const id = `roku${num.toString(16).padStart(8, "0")}`;
    if (!used.has(id)) return id;
  }
  return `roku${Date.now().toString(16).slice(-8).padStart(8, "0")}`;
}

/** Map the worker's app list -> CommitRokuDevices apps list. The worker
 *  formats each command as "App <title>" and carries the ECP app id; the
 *  engine sends "app:<id>" and the worker launches it. Capped so the fixed
 *  command set plus apps stays under the writer's 128-command limit. */
export function rokuAppsFromRoku(rk) {
  const raw = Array.isArray(rk?.apps) ? rk.apps : [];
  const out = [];
  for (const item of raw) {
    const cmd = String(item?.command ?? "").trim();
    const id = String(item?.id ?? "").trim();
    if (!id || !/^App [\w][\w _.+-]*$/.test(cmd) || cmd.length > 48) continue;
    if (out.some((a) => a.name.toLowerCase() === cmd.toLowerCase())) continue;
    out.push({ name: cmd, id });
    if (out.length >= 90) break;
  }
  return out;
}

/** Current Melodious Rokus on the hub as CommitRokuDevices specs. */
export function rokuSpecs(config) {
  const entries = config?.deviceList?.DevicesWithFeatures ?? [];
  return entries
    .filter(isRokuEntry)
    .map((entry) => {
      const cfg = rokuConfigOf(entry);
      return {
        entity: cfg.entity,
        name: cfg.name,
      };
    })
    .filter((spec) => spec.entity);
}

/** Whole device set for POST /api/roku/devices: existing + add - remove. */
export function rokuDeviceSet(config, { add = null, remove = "" } = {}) {
  let devices = rokuSpecs(config);
  if (remove) devices = devices.filter((d) => d.entity !== remove);
  if (add) {
    const entity = add.entity || makeRokuId(devices.map((d) => d.entity));
    const idx = devices.findIndex((d) => d.entity === entity);
    const next = {
      entity,
      name: String(add.name ?? "").trim(),
      ...(add.host ? { host: add.host } : {}),
      ...(add.mac ? { mac: add.mac } : {}),
      ...(Array.isArray(add.apps) ? { apps: add.apps } : {}),
    };
    if (idx >= 0) devices[idx] = next;
    else devices.push(next);
  }
  return { devices };
}

const ROKU_WAKE_COMMANDS = new Set(["PowerOn", "PowerOff"]);

/**
 * Why a command can't reach this Roku right now, or "". The hub's engine posts
 * commands to the plugin ingress without waiting for an answer, so a key for a
 * Roku that is asleep would otherwise look sent. Power commands always go
 * through: they wake the device (key-press wake, then Wake-on-LAN when a MAC
 * is configured) or are harmless when it is off.
 */
export function rokuSendBlocker(rk, command) {
  if (!rk || rk.connected || ROKU_WAKE_COMMANDS.has(command)) return "";
  return "the Roku is off or unreachable";
}

/** One-line status summary for a Roku on its device page. */
export function rokuStatusText(rk, cfg = null) {
  const host = rk?.host || "";
  const kind = rk?.isTv ? "Roku TV" : "Roku";
  if (rk?.connected) {
    const app = rk.app ? ` · ${rk.app}` : "";
    return `Connected${app}${host ? ` · ${host}` : ""}`;
  }
  const why = rk?.error ? ` (${rk.error})` : "";
  const wake = (rk?.mac || cfg?.mac)
    ? "Power On wakes it over the network."
    : "Add the Roku's MAC address in Edit details so Power On can wake it over the network.";
  return `${kind} off or unreachable${why}${host ? ` · ${host}` : ""}. ${wake}`;
}

/** Pairing/add progress copy for the worker's pair states. */
export function rokuPairStateText(state, name) {
  const label = name || "the Roku";
  switch (state) {
    case "connecting":
      return `Checking ${label}…`;
    case "paired":
      return `Found ${label}.`;
    case "failed":
      return `Could not reach ${label}.`;
    default:
      return "";
  }
}
