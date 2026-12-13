/* Xbox consoles (com.melodious.xbox plugin): the logic behind the Add an Xbox
   flow and the device page, without the DOM, so it can be tested in node.

   An Xbox here is an ordinary hub device that codexactivity's
   CommitXboxDevices writer owns: its AutoDetectedDevice.Id starts with
   "melodious-xbox-", and its {d} token is the console's id in the plugin
   worker ("xbox" + 8 hex digits). It wakes the console and reports whether it
   is awake; everything else is the catalog's IR Xbox device. There is no
   network Power Off for an Xbox, and no code to type when adding one: the
   hub asks the awake console who it is and remembers its Live ID. */

export const XBOX_TAG = "melodious-xbox-";

export function isXboxEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(XBOX_TAG);
}

export function isXboxDevice(device) {
  return isXboxEntry(device?.entry ?? device);
}

/** The Xbox's id in the plugin worker, from the device's {d} token, or "". */
export function xboxIdOf(entryOrDevice) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = tokens.find((t) => t?.Key === "{d}");
  return typeof token?.Value === "string" ? token.Value : "";
}

/** The Xbox consoles on the hub now, as the writer's device specs. */
export function xboxSpecs(config) {
  const entries = config?.deviceList?.DevicesWithFeatures ?? [];
  return entries.filter(isXboxEntry).map((entry) => ({
    entity: xboxIdOf(entry),
    name: String(entry.Device?.Name ?? ""),
  })).filter((spec) => spec.entity);
}

/**
 * The whole device set for /api/xbox/devices: what the hub has, plus `add`
 * (replacing a device for the same console), minus the console id `remove`.
 * The writer keeps device and command ids across saves, so sending the full
 * set again changes only what differs.
 */
export function xboxDeviceSet(config, { add = null, remove = "" } = {}) {
  let devices = xboxSpecs(config);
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

/** One line about an Xbox's state, for its device page. */
export function xboxStatusText(console_) {
  if (!console_) return "Not paired with the hub's Xbox plugin.";
  if (console_.connected) {
    const power = console_.on ? "On" : "Asleep";
    return `Connected · ${power} · ${console_.host}`;
  }
  const why = console_.error ? ` (${console_.error})` : "";
  return `Asleep or out of reach${why} · ${console_.host}. Power On still wakes it when its power mode is Sleep.`;
}

/** What the wait step says for the Xbox pairing state. */
export function xboxPairStateText(state, name) {
  switch (state) {
    case "connecting":
      return `Asking ${name || "the Xbox"} who it is…`;
    case "checking":
      return "Saving the Xbox on the hub…";
    default:
      return "";
  }
}
