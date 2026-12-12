/* Amazon Fire TVs (com.melodious.firetv plugin): the logic behind the Add a
   Fire TV flow and the device page, without the DOM, so it can be tested in
   node.

   A Fire TV is an ordinary hub device that codexactivity's CommitFireTvDevices
   writer owns: its AutoDetectedDevice.Id starts with "melodious-firetv-", and
   its {d} token is the TV's id in the plugin worker ("firetv" + 8 hex
   digits). Its commands are a fixed set the writer adds. Pairing is the TV's
   own "Allow USB debugging?" prompt — there is no code to type. */

export const FIRETV_TAG = "melodious-firetv-";

export function isFireTvEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(FIRETV_TAG);
}

export function isFireTvDevice(device) {
  return isFireTvEntry(device?.entry ?? device);
}

/** The Fire TV's id in the plugin worker, from the device's {d} token, or "". */
export function fireTvIdOf(entryOrDevice) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = tokens.find((t) => t?.Key === "{d}");
  return typeof token?.Value === "string" ? token.Value : "";
}

/** The Fire TVs on the hub now, as the writer's device specs. */
export function fireTvSpecs(config) {
  const entries = config?.deviceList?.DevicesWithFeatures ?? [];
  return entries.filter(isFireTvEntry).map((entry) => ({
    entity: fireTvIdOf(entry),
    name: String(entry.Device?.Name ?? ""),
  })).filter((spec) => spec.entity);
}

/**
 * The whole device set for /api/firetv/devices: what the hub has, plus `add`
 * (replacing a device for the same TV), minus the TV id `remove`. The writer
 * keeps device and command ids across saves, so sending the full set again
 * changes only what differs.
 */
export function fireTvDeviceSet(config, { add = null, remove = "" } = {}) {
  let devices = fireTvSpecs(config);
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

/** One line about a Fire TV's connection, for its device page. */
export function fireTvStatusText(tv) {
  if (!tv) return "Not paired with the hub's Fire TV plugin.";
  if (tv.connected) {
    const power = tv.on ? "On" : "In standby";
    return `Connected · ${power} · ${tv.host}`;
  }
  const why = tv.error ? ` (${tv.error})` : "";
  return `Not connected${why} · ${tv.host}. The hub will restart the helper on the TV when you use it.`;
}

/** What the wait step says for the Fire TV pairing state. */
export function fireTvPairStateText(state, name) {
  switch (state) {
    case "preparing":
      return "Getting the hub ready. The first time takes up to half a minute…";
    case "connecting":
      return `Connecting to ${name || "the Fire TV"}…`;
    case "checking":
      return "Accept the “Allow USB debugging?” prompt on your TV.";
    default:
      return "";
  }
}
