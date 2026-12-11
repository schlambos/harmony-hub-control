/* Bluetooth LE on the USB dongle (W7, Settings -> Bluetooth): pure helpers
   for the /api/ble/* state codex_webui proxies from codex_ble (hci1).
   The feature is 6.18-only: /api/version lists "ble-devices" only when
   codex_ble is bound, and the panel is shown disabled (never hidden) on
   stock 2.6.31 hubs. */

/** Whether this hub can do USB BLE at all (feature flag from /api/version). */
export function bleSupported(features) {
  return Array.isArray(features) && features.includes("ble-devices");
}

/** The status line for the dongle panel. */
export function bleStatusText({ features, enable, status } = {}) {
  if (!bleSupported(features)) return "Needs the newer hub kernel";
  if (enable && enable.supported !== true) return "Needs the newer hub kernel";
  if (!enable || enable.enabled !== true)
    return "Turned off. The dongle stays unused until this is on and the hub restarts.";
  if (!status) return "Checking the dongle…";
  if (status.bound === true)
    return `On hci1 and ready. ${status.bonds ?? 0} bonded device${status.bonds === 1 ? "" : "s"}. The built-in Bluetooth (hci0) is untouched.`;
  return "Turned on, but no dongle is answering on hci1 yet. Check the powered OTG hub and restart the hub.";
}

/** Whether the dongle controls are usable right now. */
export function bleControlsEnabled({ features, enable } = {}) {
  return bleSupported(features) && enable?.enabled === true;
}

/** A Harmony device id for a BLE address: "ble" + lowercase hex, no colons. */
export function bleDeviceId(address) {
  const hex = String(address ?? "").replace(/[^0-9a-f]/gi, "").toLowerCase();
  return /^[0-9a-f]{12}$/.test(hex) ? `ble${hex}` : null;
}

/** Scan results from codex_ble, defensively shaped for display. */
export function bleScanDevices(scan) {
  const list = Array.isArray(scan?.devices) ? scan.devices : [];
  return list
    .filter((d) => d && typeof d.address === "string")
    .map((d) => ({
      address: d.address,
      addrType: d.addrType === 1 ? 1 : 0,
      name: typeof d.name === "string" ? d.name : "",
      rssi: Number.isFinite(d.rssi) ? d.rssi : null,
      uuids: Array.isArray(d.uuids) ? d.uuids.filter((u) => typeof u === "string") : [],
    }));
}

/** Bonded peers from codex_ble (identities only; key material never leaves). */
export function bleBonds(bondsJson) {
  const list = Array.isArray(bondsJson?.bonds) ? bondsJson.bonds : [];
  return list
    .filter((b) => b && typeof b.address === "string")
    .map((b) => ({
      address: b.address,
      addrType: b.addrType === 1 ? 1 : 0,
      secureConnections: b.secureConnections === true,
    }));
}
