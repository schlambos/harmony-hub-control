/* Enigma2 receivers (com.melodious.enigma2 plugin): the logic behind the Add
   an Enigma2 receiver flow and the device page, without the DOM, so it can be
   tested in node.

   An Enigma2 receiver is an ordinary hub device that codexactivity's
   CommitEnigma2Devices writer owns: its AutoDetectedDevice.Id starts with
   "melodious-enigma2-", and its {d} token is the receiver's id in the plugin
   worker ("enigma2" + 8 hex digits). Its commands are a fixed set the writer
   adds. Adding one is a connection test: the hub reads the receiver's power
   state over OpenWebif (HTTP or HTTPS, with any login typed in) — there is
   nothing to confirm on the receiver itself. */

export const ENIGMA2_TAG = "melodious-enigma2-";

export function isEnigma2Entry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(ENIGMA2_TAG);
}

export function isEnigma2Device(device) {
  return isEnigma2Entry(device?.entry ?? device);
}

/** The receiver's id in the plugin worker, from the device's {d} token, or "". */
export function enigma2IdOf(entryOrDevice) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = tokens.find((t) => t?.Key === "{d}");
  return typeof token?.Value === "string" ? token.Value : "";
}

/** The Enigma2 receivers on the hub now, as the writer's device specs. */
export function enigma2Specs(config) {
  const entries = config?.deviceList?.DevicesWithFeatures ?? [];
  return entries.filter(isEnigma2Entry).map((entry) => ({
    entity: enigma2IdOf(entry),
    name: String(entry.Device?.Name ?? ""),
  })).filter((spec) => spec.entity);
}

/**
 * The whole device set for /api/enigma2/devices: what the hub has, plus `add`
 * (replacing a device for the same receiver), minus the receiver id `remove`.
 * The writer keeps device and command ids across saves, so sending the full
 * set again changes only what differs.
 */
export function enigma2DeviceSet(config, { add = null, remove = "" } = {}) {
  let devices = enigma2Specs(config);
  if (remove) devices = devices.filter((d) => d.entity !== remove);
  if (add) {
    devices = devices.filter((d) => d.entity !== add.entity);
    devices.push({
      entity: add.entity,
      name: String(add.name ?? "").trim(),
    });
  }
  return { devices };
}

/** One line about an Enigma2 receiver's connection, for its device page. */
export function enigma2StatusText(box) {
  if (!box) return "Not paired with the hub's Enigma2 plugin.";
  if (box.connected) {
    const power = !box.power_known || box.power === "unknown" ? "Power unknown"
      : box.on ? "On" : "In standby";
    return `Connected · ${power} · ${box.host}`;
  }
  const why = box.error ? ` (${box.error})` : "";
  return `Not connected${why} · ${box.host}. If the receiver is in deep standby it cannot be reached until it is woken.`;
}

/** What the wait step says for the Enigma2 connection-test state. */
export function enigma2PairStateText(state, name) {
  switch (state) {
    case "connecting":
      return `Testing the connection to ${name || "the receiver"}…`;
    case "checking":
      return "The receiver answered. Saving it on the hub…";
    default:
      return "";
  }
}

/**
 * A receiver address as the person typed it: an IPv4 address or a hostname,
 * with a pasted "http://" / "https://" and trailing path or slash removed.
 * "" when it is not a plausible address or hostname.
 */
export function normalizeEnigma2Host(input) {
  let host = String(input ?? "").trim().toLowerCase();
  host = host.replace(/^https?:\/\//, "").split("/")[0].split("?")[0].trim();
  if (!host || host.length > 253 || /\s/.test(host)) return "";
  if (!/^[a-z0-9._-]+$/.test(host)) return "";
  if (!/^[a-z0-9]/.test(host) || !/[a-z0-9]$/.test(host)) return "";
  for (const label of host.split(".")) {
    if (!label || label.length > 63) return "";
    if (!/^[a-z0-9]([a-z0-9_-]*[a-z0-9])?$/.test(label)) return "";
  }
  return host;
}

/**
 * The port for a connection test: what was typed, with the usual swap —
 * port 80 with HTTPS means the typed default, so use 443 (and back).
 * null when the typed port is not 1–65535.
 */
export function enigma2PortFor(https, typedPort) {
  const typed = String(typedPort ?? "").trim();
  if (!typed) return https ? 443 : 80;
  if (!/^\d+$/.test(typed)) return null;
  const port = Number(typed);
  if (port < 1 || port > 65535) return null;
  if (https && port === 80) return 443;
  if (!https && port === 443) return 80;
  return port;
}
