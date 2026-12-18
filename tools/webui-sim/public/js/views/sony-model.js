/* Sony Bravia TVs (com.melodious.sony): pure data, validation, and status
   helpers, importable under node:test without DOM dependencies.

   A Melodious Sony TV is a TransportType 64 hub device owned by
   codexactivity's CommitSonyDevices writer:
     - AutoDetectedDevice.Id starts with "melodious-sony-"
     - Tokens.Parameters carries only {d} (the worker's "sony<hex>" id); the
       TV's address, pre-shared key, learned button codes and inputs live
       in the plugin worker's vault, never in DeviceList.json and never
       shown back to the app (only "configured" for the key). */

export const SONY_TAG = "melodious-sony-";

export function isSonyEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(SONY_TAG);
}

export function isSonyDevice(device) {
  return isSonyEntry(device?.entry ?? device);
}

function tokenValue(entryOrDevice, key) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = Array.isArray(tokens) ? tokens.find((t) => t?.Key === key) : null;
  return typeof token?.Value === "string" ? token.Value : "";
}

/** The TV's stable worker id ("sony<hex>"), or "". */
export function sonyIdOf(entryOrDevice) {
  return tokenValue(entryOrDevice, "{d}");
}

/** Stored Sony config from Device.Tokens.Parameters (address and key live
 *  in the worker, so only the id and the hub device name are here). */
export function sonyConfigOf(entryOrDevice) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  return {
    entity: sonyIdOf(entry),
    name: String(entry?.Device?.Name ?? ""),
  };
}

/** Strict IPv4 address normalization, or null. */
export function normalizeSonyHost(text) {
  const raw = String(text ?? "").trim();
  const parts = raw.split(".");
  if (parts.length !== 4) return null;
  for (const p of parts) {
    if (!/^\d{1,3}$/.test(p) || Number(p) > 255) return null;
  }
  return parts.map(Number).join(".");
}

/** Optional 6-byte MAC address normalization (for Wake-on-LAN Power On). */
export function normalizeSonyMac(text) {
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
    return { error: "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33." };
  }
  if (hex === "000000000000" || hex === "FFFFFFFFFFFF") {
    return { error: "MAC address cannot be all zeros or all FF." };
  }
  const pairs = [];
  for (let i = 0; i < 12; i += 2) pairs.push(hex.slice(i, i + 2));
  return { mac: pairs.join(":") };
}

/** Hub device name check: 1-64 printable chars, no quotes or backslashes. */
export function sonyNameProblem(name) {
  const text = String(name ?? "").trim();
  if (!text) return "Give the TV a name.";
  if (text.length > 64) return "The name can have up to 64 characters.";
  if (/[\u0000-\u001f\u007f"\\]/.test(text)) return "The name can't contain quotes or backslashes.";
  return "";
}

/**
 * The pre-shared key check, mirroring the worker: printable ASCII, no
 * tabs or control characters (it rides in an HTTP header). A blank key
 * is fine only when editing a TV the hub already knows ("keep the
 * current key"); adding a TV always needs the key.
 */
export function sonyPskProblem(psk, { editing = false } = {}) {
  const text = String(psk ?? "");
  if (!text.trim()) {
    return editing ? "" : "Enter the pre-shared key you set on the TV (Network > IP control > Authentication).";
  }
  if (text.length > 64) return "The pre-shared key can have up to 64 characters.";
  if (/[\u0000-\u001f\u007f]/.test(text)) return "The pre-shared key can't contain tabs or control characters.";
  return "";
}

/** Validate add/edit form fields; returns { spec } or { error, field }. */
export function validateSonyForm({ name, host, mac = "", psk = "", editing = false }) {
  const nameErr = sonyNameProblem(name);
  if (nameErr) return { error: nameErr, field: "name" };

  const cleanHost = normalizeSonyHost(host);
  if (!cleanHost) return { error: "Enter the TV's IPv4 address, such as 192.168.1.40.", field: "host" };

  const pskErr = sonyPskProblem(psk, { editing });
  if (pskErr) return { error: pskErr, field: "psk" };

  const macRes = normalizeSonyMac(mac);
  if (macRes.error) return { error: macRes.error, field: "mac" };

  return {
    spec: {
      name: String(name).trim(),
      host: cleanHost,
      mac: macRes.mac,
      psk: String(psk ?? ""),
    },
  };
}

/** Generate a fresh stable Sony id ("sony" + 8 hex chars) not in existingIds. */
export function makeSonyId(existingIds = new Set()) {
  const used = existingIds instanceof Set ? existingIds : new Set(existingIds);
  for (let i = 0; i < 64; i += 1) {
    const num = Math.floor(Math.random() * 0x100000000) >>> 0;
    const id = `sony${num.toString(16).padStart(8, "0")}`;
    if (!used.has(id)) return id;
  }
  return `sony${Date.now().toString(16).slice(-8).padStart(8, "0")}`;
}

/** Current Melodious Sony TVs on the hub as CommitSonyDevices specs. */
export function sonySpecs(config) {
  const entries = config?.deviceList?.DevicesWithFeatures ?? [];
  return entries
    .filter(isSonyEntry)
    .map((entry) => {
      const cfg = sonyConfigOf(entry);
      return {
        entity: cfg.entity,
        name: cfg.name,
      };
    })
    .filter((spec) => spec.entity);
}

/** Whole device set for POST /api/sony/devices: existing + add - remove. */
export function sonyDeviceSet(config, { add = null, remove = "" } = {}) {
  let devices = sonySpecs(config);
  if (remove) devices = devices.filter((d) => d.entity !== remove);
  if (add) {
    const entity = add.entity || makeSonyId(devices.map((d) => d.entity));
    const idx = devices.findIndex((d) => d.entity === entity);
    const next = {
      entity,
      name: String(add.name ?? "").trim(),
    };
    if (idx >= 0) devices[idx] = next;
    else devices.push(next);
  }
  return { devices };
}

/** One-line status summary for a Sony TV on its device page. */
export function sonyStatusText(tv, cfg = null) {
  const host = tv?.host || "";
  if (tv?.connected) {
    const power = tv.power === "on" ? "On" : tv.power === "standby" ? "In standby" : "Off";
    const input = tv.input ? ` · ${tv.input}` : "";
    const volume = typeof tv.volume === "number" && tv.volume >= 0
      ? ` · volume ${tv.volume}${tv.muted ? " (muted)" : ""}` : "";
    return `${power}${input}${volume}${host ? ` · ${host}` : ""}`;
  }
  const why = tv?.error ? ` (${tv.error})` : "";
  const wake = (tv?.mac || cfg?.mac)
    ? "Power On wakes it over the network."
    : "Turn on “Remote start” in the TV's network settings so Power On can wake it.";
  return `Sony Bravia off or unreachable${why}${host ? ` · ${host}` : ""}. ${wake}`;
}

/** Pairing/add progress copy for the worker's pair states. */
export function sonyPairStateText(state, name) {
  const label = name || "the TV";
  switch (state) {
    case "connecting":
      return `Checking ${label} with its pre-shared key…`;
    case "paired":
      return `Found ${label}.`;
    case "failed":
      return `Could not reach ${label}.`;
    default:
      return "";
  }
}
