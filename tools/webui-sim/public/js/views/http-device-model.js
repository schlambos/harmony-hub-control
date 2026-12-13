// Keep endpoint data out of Harmony resources. The token links a device
// to its private configuration even when the user changes its name.
export function isHttpDevice(device) {
  return String(device?.entry?.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-http-");
}

export function httpDeviceId(device) {
  const tokens = device.entry.Device.Tokens?.Parameters ?? [];
  return tokens.find((token) => token.Key === "{d}")?.Value;
}

export function newHttpDevice() {
  return {
    entity: "http" + Date.now().toString(16),
    name: "",
    commands: [
      { name: "PowerOn", method: "GET", url: "" },
      { name: "PowerOff", method: "GET", url: "" },
    ],
  };
}

// The writer replaces the whole family. Re-read it before saving so changes
// to a different device made while this sheet was open are preserved.
export function updatedHttpDevices(devices, original, edited) {
  const current = devices.find((item) => item.entity === edited.entity);
  if (JSON.stringify(current) !== JSON.stringify(original)) {
    throw new Error("This HTTP device changed. Reopen the editor and try again.");
  }
  if (!current) return [...devices, edited];
  return devices.map((item) => item === current ? edited : item);
}

// Resolve by name because saves and restores can change the command order.
// Reuse the Commands tab's data-cmd handler for the same send and feedback.
export function httpPowerButtons(device) {
  if (!isHttpDevice(device)) return "";
  const on = device.commands.findIndex((command) => command.name === "PowerOn");
  const off = device.commands.findIndex((command) => command.name === "PowerOff");
  if (on < 0 || off < 0) return "";
  return `<div class="http-power-buttons" role="group" aria-label="Device power">
    <button type="button" class="btn btn-filled" data-cmd="${on}">Power On</button>
    <button type="button" class="btn btn-outlined" data-cmd="${off}">Power Off</button>
  </div>`;
}
