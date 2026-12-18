/* Sonos speakers (com.melodious.sonos): pure data, validation, and status
   helpers, importable under node:test without DOM dependencies.

   A Melodious Sonos is a TransportType 64 hub device owned by codexactivity's
   CommitSonosDevices writer:
     - AutoDetectedDevice.Id starts with "melodious-sonos-"
     - Tokens.Parameters carries only {d} (the worker's "sonos<hex>" id); the
       speaker's address, identity and Favourites list live in the plugin
       worker's vault, never in DeviceList.json. There is no pairing secret:
       the worker only ever talks UPnP to the speaker on the LAN. */

export const SONOS_TAG = "melodious-sonos-";

export function isSonosEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(SONOS_TAG);
}

export function isSonosDevice(device) {
  return isSonosEntry(device?.entry ?? device);
}

function tokenValue(entryOrDevice, key) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = Array.isArray(tokens) ? tokens.find((t) => t?.Key === key) : null;
  return typeof token?.Value === "string" ? token.Value : "";
}

/** The speaker's stable worker id ("sonos<hex>"), or "". */
export function sonosIdOf(entryOrDevice) {
  return tokenValue(entryOrDevice, "{d}");
}

/** Stored Sonos config from Device.Tokens.Parameters (address and favourites
 *  live in the worker, so only the id and the hub device name are here). */
export function sonosConfigOf(entryOrDevice) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  return {
    entity: sonosIdOf(entry),
    name: String(entry?.Device?.Name ?? ""),
  };
}

/** Strict IPv4 address normalization, or null. */
export function normalizeSonosHost(text) {
  const raw = String(text ?? "").trim();
  const parts = raw.split(".");
  if (parts.length !== 4) return null;
  for (const p of parts) {
    if (!/^\d{1,3}$/.test(p) || Number(p) > 255) return null;
  }
  return parts.map(Number).join(".");
}

/** Hub device name check: 1-64 printable chars, no quotes or backslashes. */
export function sonosNameProblem(name) {
  const text = String(name ?? "").trim();
  if (!text) return "Give the speaker a name.";
  if (text.length > 64) return "The name can have up to 64 characters.";
  if (/[\u0000-\u001f\u007f"\\]/.test(text)) return "The name can't contain quotes or backslashes.";
  return "";
}

/** Validate add/edit form fields; returns { spec } or { error, field }. */
export function validateSonosForm({ name, host }) {
  const nameErr = sonosNameProblem(name);
  if (nameErr) return { error: nameErr, field: "name" };

  const cleanHost = normalizeSonosHost(host);
  if (!cleanHost) return { error: "Enter the speaker's IPv4 address, such as 192.168.1.40.", field: "host" };

  return {
    spec: {
      name: String(name).trim(),
      host: cleanHost,
    },
  };
}

/** Generate a fresh stable Sonos id ("sonos" + 8 hex chars) not in existingIds. */
export function makeSonosId(existingIds = new Set()) {
  const used = existingIds instanceof Set ? existingIds : new Set(existingIds);
  for (let i = 0; i < 64; i += 1) {
    const num = Math.floor(Math.random() * 0x100000000) >>> 0;
    const id = `sonos${num.toString(16).padStart(8, "0")}`;
    if (!used.has(id)) return id;
  }
  return `sonos${Date.now().toString(16).slice(-8).padStart(8, "0")}`;
}

/** Map the worker's Favourites list -> CommitSonosDevices favourites list.
 *  The worker formats each command as "Favourite <title>" and carries the
 *  FV:2 item id suffix; the engine sends "fav:<id>" and the worker plays
 *  it. Capped so the fixed command set plus Favourites stays under the
 *  writer's command limit. */
export function sonosFavouritesFromSpeaker(sn) {
  const raw = Array.isArray(sn?.favourites) ? sn.favourites : [];
  const out = [];
  for (const item of raw) {
    const cmd = String(item?.command ?? "").trim();
    const id = String(item?.id ?? "").trim();
    if (!id || !/^Favourite [\w][\w _.+-]*$/.test(cmd) || cmd.length > 48) continue;
    if (out.some((a) => a.name.toLowerCase() === cmd.toLowerCase())) continue;
    out.push({ name: cmd, id });
    if (out.length >= 48) break;
  }
  return out;
}

/** Current Melodious Sonos speakers on the hub as CommitSonosDevices specs. */
export function sonosSpecs(config) {
  const entries = config?.deviceList?.DevicesWithFeatures ?? [];
  return entries
    .filter(isSonosEntry)
    .map((entry) => {
      const cfg = sonosConfigOf(entry);
      return {
        entity: cfg.entity,
        name: cfg.name,
      };
    })
    .filter((spec) => spec.entity);
}

/** Whole device set for POST /api/sonos/devices: existing + add - remove. */
export function sonosDeviceSet(config, { add = null, remove = "" } = {}) {
  let devices = sonosSpecs(config);
  if (remove) devices = devices.filter((d) => d.entity !== remove);
  if (add) {
    const entity = add.entity || makeSonosId(devices.map((d) => d.entity));
    const idx = devices.findIndex((d) => d.entity === entity);
    const next = {
      entity,
      name: String(add.name ?? "").trim(),
      ...(add.host ? { host: add.host } : {}),
      ...(Array.isArray(add.favourites) ? { favourites: add.favourites } : {}),
    };
    if (idx >= 0) devices[idx] = next;
    else devices.push(next);
  }
  return { devices };
}

/**
 * Why a command can't reach this speaker right now, or "". The hub's engine
 * posts commands to the plugin ingress without waiting for an answer, so a
 * key for a speaker that is off or unreachable would otherwise look sent.
 */
export function sonosSendBlocker(sn, command) {
  if (!sn || sn.connected) return "";
  return "the speaker isn't answering";
}

/** The speaker's switchable inputs ("Line-In, TV"), or "" when it has none
 *  the worker knows of. */
export function sonosInputsText(sn) {
  const parts = [];
  if (sn?.hasLineIn) parts.push("Line-In");
  if (sn?.hasTv) parts.push("TV");
  return parts.join(", ");
}

/** One-line status summary for a speaker on its device page. */
export function sonosStatusText(sn, cfg = null) {
  const host = sn?.host || "";
  const kind = sn?.model || "Sonos speaker";
  if (sn?.connected) {
    const bits = [];
    if (typeof sn.volume === "number") bits.push(`volume ${sn.volume}${sn.muted ? " (muted)" : ""}`);
    else if (sn.muted) bits.push("muted");
    if (sn.grouped) bits.push("grouped with another speaker");
    const inputs = sonosInputsText(sn);
    if (inputs) bits.push(`inputs ${inputs}`);
    const state = sn.power === "on" ? "Playing" : sn.power === "standby" ? "Paused/stopped" : "";
    const head = [state, ...bits].filter(Boolean).join(" · ");
    return `${head ? `${head} · ` : ""}${host}`;
  }
  const why = sn?.error ? ` (${sn.error})` : "";
  return `${kind} off or unreachable${why}${host ? ` · ${host}` : ""}.`;
}

/** Pairing/add progress copy for the worker's pair states. */
export function sonosPairStateText(state, name) {
  const label = name || "the speaker";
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
