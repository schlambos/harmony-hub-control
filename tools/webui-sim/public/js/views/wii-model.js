/* Nintendo Wii power devices (Bluetooth Classic remote emulation): pure data
   and validation logic, importable under node:test.

   A Wii power device is an ordinary TransportType 64 hub device that
   codexactivity's CommitWiiDevices writer owns:
     - AutoDetectedDevice.Id starts with "melodious-wii-"
     - Tokens.Parameters carries {d} (stable id "wii<hex>") and {wmac}
       (the console's own Bluetooth MAC)
     - Commands are the fixed PowerOn / PowerOff / PowerToggle set; a discrete
       PowerFeature wires PowerOn to PowerOnActions and PowerOff to
       PowerOffActions. */

export const WII_TAG = "melodious-wii-";

export const WII_COMMAND_NAMES = Object.freeze(["PowerOn", "PowerOff", "PowerToggle"]);

export function isWiiEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(WII_TAG);
}

export function isWiiDevice(device) {
  return isWiiEntry(device?.entry ?? device);
}

function tokenValue(entryOrDevice, key) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = Array.isArray(tokens) ? tokens.find((t) => t?.Key === key) : null;
  return typeof token?.Value === "string" ? token.Value : "";
}

/** The device's stable Wii id ("wii<hex>"), or "". */
export function wiiIdOf(entryOrDevice) {
  return tokenValue(entryOrDevice, "{d}");
}

/** Stored Wii power config from Device.Tokens.Parameters. */
export function wiiConfigOf(entryOrDevice) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  return {
    entity: wiiIdOf(entry),
    name: String(entry?.Device?.Name ?? ""),
    wiiMac: tokenValue(entry, "{wmac}").toUpperCase(),
  };
}

/**
 * Validate and normalize a 6-byte Bluetooth MAC address.
 * Accepts AA:BB:CC:DD:EE:FF, AA-BB-CC-DD-EE-FF, or AABBCCDDEEFF.
 * Rejects non-hex, mixed separators, all-zero and FF:FF:FF:FF:FF:FF.
 */
export function normalizeMac(text, label = "MAC address") {
  const raw = String(text ?? "").trim();
  if (!raw) return { error: `Enter the ${label}.` };
  let hex = "";
  if (/^[0-9a-fA-F]{2}(:[0-9a-fA-F]{2}){5}$/.test(raw)) {
    hex = raw.replace(/:/g, "").toUpperCase();
  } else if (/^[0-9a-fA-F]{2}(-[0-9a-fA-F]{2}){5}$/.test(raw)) {
    hex = raw.replace(/-/g, "").toUpperCase();
  } else if (/^[0-9a-fA-F]{12}$/.test(raw)) {
    hex = raw.toUpperCase();
  } else {
    return { error: `${label} must be 6 hex bytes, such as AA:BB:CC:11:22:33.` };
  }
  if (hex === "000000000000" || hex === "FFFFFFFFFFFF") {
    return { error: `${label} cannot be all zeros or all FF.` };
  }
  const bytes = [];
  for (let i = 0; i < 12; i += 2) bytes.push(Number.parseInt(hex.slice(i, i + 2), 16));
  const mac = bytes.map((b) => b.toString(16).toUpperCase().padStart(2, "0")).join(":");
  return { mac, bytes };
}

/** Validate a hub device name: 1-64 chars, no control chars, quotes or backslashes. */
export function wiiNameProblem(name) {
  const text = String(name ?? "").trim();
  if (!text) return "Give this Wii device a name.";
  if (text.length > 64) return "The name can have up to 64 characters.";
  if (/[\u0000-\u001f\u007f"\\]/.test(text)) return "The name can't contain quotes or backslashes.";
  return "";
}

/** Validate the complete add/edit form; returns { spec } or { error, field }. */
export function validateWiiForm({ name, wiiMac }) {
  const nameErr = wiiNameProblem(name);
  if (nameErr) return { error: nameErr, field: "name" };

  const mac = normalizeMac(wiiMac, "Wii Bluetooth MAC");
  if (mac.error) return { error: mac.error, field: "wiiMac" };

  return {
    spec: {
      name: String(name).trim(),
      wiiMac: mac.mac,
    },
  };
}

/** Generate a fresh stable Wii id ("wii" + 8 hex chars) not in existingIds. */
export function makeWiiId(existingIds = new Set()) {
  const used = existingIds instanceof Set ? existingIds : new Set(existingIds);
  for (let i = 0; i < 64; i += 1) {
    const num = Math.floor(Math.random() * 0x100000000) >>> 0;
    const id = `wii${num.toString(16).padStart(8, "0")}`;
    if (!used.has(id)) return id;
  }
  return `wii${Date.now().toString(16).slice(-8).padStart(8, "0")}`;
}

/** Current Wii power devices on the hub, as CommitWiiDevices specs. */
export function wiiSpecs(config) {
  const entries = config?.deviceList?.DevicesWithFeatures ?? [];
  return entries
    .filter(isWiiEntry)
    .map((entry) => {
      const cfg = wiiConfigOf(entry);
      return { entity: cfg.entity, name: cfg.name, wiiMac: cfg.wiiMac };
    })
    .filter((spec) => spec.entity && spec.wiiMac);
}

/** Whole device set for POST /api/wii/devices: existing + add - remove. */
export function wiiDeviceSet(config, { add = null, remove = "" } = {}) {
  let devices = wiiSpecs(config);
  if (remove) devices = devices.filter((d) => d.entity !== remove);
  if (add) {
    const entity = add.entity || makeWiiId(devices.map((d) => d.entity));
    const idx = devices.findIndex((d) => d.entity === entity);
    const next = {
      entity,
      name: String(add.name ?? "").trim(),
      wiiMac: add.wiiMac,
    };
    if (idx >= 0) devices[idx] = next;
    else devices.push(next);
  }
  return { devices };
}
