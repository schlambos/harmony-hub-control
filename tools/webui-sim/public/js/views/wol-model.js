/* Wake on LAN targets: pure data and validation logic, importable under
   node:test.

   A Wake on LAN target is an ordinary TransportType 64 hub device that
   codexactivity's CommitWolDevices writer owns:
     - AutoDetectedDevice.Id starts with "melodious-wol-"
     - Tokens.Parameters carries {d} (stable id "wol<hex>") and {mac}
     - Commands has a single "Wake" command wired to PowerOnActions;
       PowerOffActions is empty (no-op). The hub sends the wake signal
       from codex_webui's /api/wol/cmd when Wake is sent. */

import { normalizeMac } from "./switch2-model.js";

export const WOL_TAG = "melodious-wol-";

export function isWolEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(WOL_TAG);
}

export function isWolDevice(device) {
  return isWolEntry(device?.entry ?? device);
}

function tokenValue(entryOrDevice, key) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = Array.isArray(tokens) ? tokens.find((t) => t?.Key === key) : null;
  return typeof token?.Value === "string" ? token.Value : "";
}

/** The target's stable Wake on LAN id ("wol<hex>"), or "". */
export function wolIdOf(entryOrDevice) {
  return tokenValue(entryOrDevice, "{d}");
}

/** Stored Wake on LAN config from Device.Tokens.Parameters. */
export function wolConfigOf(entryOrDevice) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  return {
    entity: wolIdOf(entry),
    name: String(entry?.Device?.Name ?? ""),
    mac: tokenValue(entry, "{mac}").toUpperCase(),
  };
}

/** Validate a hub device name: 1-64 chars, no control chars, quotes or backslashes. */
export function wolNameProblem(name) {
  const text = String(name ?? "").trim();
  if (!text) return "Give the Wake on LAN target a name.";
  if (text.length > 64) return "The name can have up to 64 characters.";
  if (/[\u0000-\u001f\u007f"\\]/.test(text)) return "The name can't contain quotes or backslashes.";
  return "";
}

/** Validate the complete add/edit form; returns { spec } or { error, field }. */
export function validateWolForm({ name, mac }) {
  const nameErr = wolNameProblem(name);
  if (nameErr) return { error: nameErr, field: "name" };

  const macRes = normalizeMac(mac, "MAC address");
  if (macRes.error) return { error: macRes.error, field: "mac" };

  return {
    spec: {
      name: String(name).trim(),
      mac: macRes.mac,
    },
  };
}

/** Generate a fresh stable Wake on LAN id ("wol" + 8 hex chars) not in existingIds. */
export function makeWolId(existingIds = new Set()) {
  const used = existingIds instanceof Set ? existingIds : new Set(existingIds);
  for (let i = 0; i < 64; i += 1) {
    const num = Math.floor(Math.random() * 0x100000000) >>> 0;
    const id = `wol${num.toString(16).padStart(8, "0")}`;
    if (!used.has(id)) return id;
  }
  return `wol${Date.now().toString(16).slice(-8).padStart(8, "0")}`;
}

/** Current Wake on LAN targets on the hub, as CommitWolDevices specs. */
export function wolSpecs(config) {
  const entries = config?.deviceList?.DevicesWithFeatures ?? [];
  return entries
    .filter(isWolEntry)
    .map((entry) => {
      const cfg = wolConfigOf(entry);
      return {
        entity: cfg.entity,
        name: cfg.name,
        mac: cfg.mac,
      };
    })
    .filter((spec) => spec.entity && spec.mac);
}

/** Whole device set for POST /api/wol/devices: existing + add - remove. */
export function wolDeviceSet(config, { add = null, remove = "" } = {}) {
  let devices = wolSpecs(config);
  if (remove) devices = devices.filter((d) => d.entity !== remove);
  if (add) {
    const entity = add.entity || makeWolId(devices.map((d) => d.entity));
    const idx = devices.findIndex((d) => d.entity === entity);
    const next = {
      entity,
      name: String(add.name ?? "").trim(),
      mac: add.mac,
    };
    if (idx >= 0) devices[idx] = next;
    else devices.push(next);
  }
  return { devices };
}
