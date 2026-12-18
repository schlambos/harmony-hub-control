/* Denon and Marantz receivers and HEOS players (com.melodious.denon
   plugin): the logic behind the Add a Denon / HEOS flow and the device
   page, without the DOM, so it can be tested in node.

   Both kinds are ordinary hub devices that codexactivity's writers own:
   a receiver's AutoDetectedDevice.Id starts with "melodious-denonavr-"
   and a HEOS player's with "melodious-heos-"; each {d} token is the
   device's id in the plugin worker ("denonavr" or "heos" + 8 hex
   digits). Fixed commands come from the writer; the receiver's renamed
   inputs and a HEOS player's favourites ride along in the device set
   and become renamed input commands / "Favourite …" commands. */

export const DENON_AVR_TAG = "melodious-denonavr-";
export const DENON_HEOS_TAG = "melodious-heos-";

export function isDenonAvrEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(DENON_AVR_TAG);
}

export function isDenonHeosEntry(entry) {
  return String(entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith(DENON_HEOS_TAG);
}

export function isDenonDevice(device) {
  const entry = device?.entry ?? device;
  return isDenonAvrEntry(entry) || isDenonHeosEntry(entry);
}

export function isDenonAvrDevice(device) {
  return isDenonAvrEntry(device?.entry ?? device);
}

export function isDenonHeosDevice(device) {
  return isDenonHeosEntry(device?.entry ?? device);
}

/** The device's id in the plugin worker, from its {d} token, or "". */
export function denonIdOf(entryOrDevice) {
  const entry = entryOrDevice?.entry ?? entryOrDevice;
  const tokens = entry?.Device?.Tokens?.Parameters ?? [];
  const token = tokens.find((t) => t?.Key === "{d}");
  return typeof token?.Value === "string" ? token.Value : "";
}

/** { id, name, manufacturer, model, kind } for a hub device, or null. */
export function denonConfigOf(device) {
  const entry = device?.entry ?? device;
  if (!isDenonDevice(entry)) return null;
  return {
    id: denonIdOf(entry),
    name: String(entry?.Device?.Name ?? device?.name ?? ""),
    manufacturer: String(entry?.Device?.Manufacturer ?? ""),
    model: String(entry?.Device?.Model ?? ""),
    kind: isDenonHeosEntry(entry) ? "heos" : "avr",
  };
}

function specsOf(config, isEntry) {
  const entries = config?.deviceList?.DevicesWithFeatures ?? [];
  return entries.filter(isEntry).map((entry) => ({
    entity: denonIdOf(entry),
    name: String(entry.Device?.Name ?? ""),
    ...(entry.Device?.Manufacturer ? { manufacturer: String(entry.Device.Manufacturer) } : {}),
    ...(entry.Device?.Model ? { model: String(entry.Device.Model) } : {}),
  })).filter((spec) => spec.entity);
}

/** The receivers on the hub now, as writer device specs. */
export function denonAvrSpecs(config) {
  return specsOf(config, isDenonAvrEntry);
}

/** The HEOS players on the hub now, as writer device specs. */
export function denonHeosSpecs(config) {
  return specsOf(config, isDenonHeosEntry);
}

function deviceSet(specs, { add = null, remove = "" } = {}) {
  let devices = specs;
  if (remove) devices = devices.filter((d) => d.entity !== remove);
  if (add) {
    devices = devices.filter((d) => d.entity !== add.entity);
    devices.push({
      entity: add.entity,
      name: String(add.name ?? "").trim(),
      ...(add.manufacturer ? { manufacturer: add.manufacturer } : {}),
      ...(add.model ? { model: add.model } : {}),
      ...(add.inputs?.length ? { inputs: add.inputs } : {}),
      ...(add.favourites?.length ? { favourites: add.favourites } : {}),
    });
  }
  return { devices };
}

/**
 * The whole receiver set for /api/denon/devices: what the hub has, plus
 * `add` (replacing the receiver with the same id), minus the id `remove`.
 * `add.inputs` carries the receiver's renamed inputs from the worker.
 */
export function denonAvrDeviceSet(config, opts = {}) {
  return deviceSet(denonAvrSpecs(config), opts);
}

/**
 * The whole HEOS set for /api/denon/heos-devices. `add.favourites` carries
 * the player's favourites as { name: "Favourite …", mid }.
 */
export function denonHeosDeviceSet(config, opts = {}) {
  return deviceSet(denonHeosSpecs(config), opts);
}

/** The renamed inputs a worker device reports, as writer input specs. */
export function denonInputsFromDevice(dev) {
  return (dev?.inputs ?? [])
    .filter((i) => i?.code && i?.name)
    .map((i) => ({ code: String(i.code), name: String(i.name) }));
}

/** The favourites a worker HEOS device reports, as writer favourite specs. */
export function denonFavouritesFromDevice(dev) {
  return (dev?.favourites ?? [])
    .filter((f) => f?.name && f?.mid)
    .map((f) => ({ name: `Favourite ${String(f.name)}`, mid: String(f.mid) }));
}

/** One line about a receiver's or player's connection, for its device page. */
export function denonStatusText(dev, cfg) {
  const what = cfg?.kind === "heos" ? "HEOS player" : "receiver";
  if (!dev) return `Not paired with the hub's Denon plugin.`;
  if (dev.connected) {
    const power = dev.power === "on" ? "On" : dev.power === "standby" ? "In standby" : "Power unknown";
    if (cfg?.kind === "heos") {
      const state = dev.playstate && dev.playstate !== "unknown" ? ` · ${dev.playstate}` : "";
      return `Connected · ${power}${state} · ${dev.host}`;
    }
    const input = dev.input ? ` · ${dev.input}` : "";
    return `Connected · ${power}${input} · ${dev.host}`;
  }
  const why = dev.error ? ` (${dev.error})` : "";
  return `Not connected${why} · ${dev.host}. Check the ${what} is powered (network control set to Always On) and on this network.`;
}

/** What the wait step says while the hub contacts the device. */
export function denonPairStateText(state, name) {
  switch (state) {
    case "preparing":
      return `Contacting ${name || "the device"} over the network…`;
    default:
      return "";
  }
}
