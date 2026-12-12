/* Home-control devices added in the Logitech app (#352).
   They live in the hub's AutomationConfig.json, not in DeviceList, so the
   Devices list shows them in their own group with a Remove button. The hub
   answers GET /api/home-control/devices with what a removal would clear
   (`alsoClears`), so the confirm sheet can name it before anything changes.
   Melodious's own Home Assistant devices are ordinary DeviceList devices and
   are never in this group: the integration manages them. */

/** The group's heading, shared by the web and Android Devices pages. */
export const HOME_CONTROL_GROUP_LABEL = "Home control (added in the Logitech app)";

/** The devices the hub reports, in the hub's order. Anything else is ignored
    rather than rendered, so a hub that answers an older shape shows nothing. */
export function homeControlDevices(answer) {
  const list = answer?.devices;
  if (!Array.isArray(list)) return [];
  return list.filter((device) => typeof device?.id === "string" && device.id !== "");
}

/** True when the hub has this device on its removed list (#504): it stays
    listed so it can be added back, but it is out of AutomationConfig (or
    about to be swept back out) and out of the LIGHTS group. */
export function homeControlIgnored(device) {
  return device?.ignored === true;
}

/** One line under a device: what it is and which bridge or account it is on. */
export function homeControlSubtitle(device) {
  const kind = String(device?.type ?? "");
  const what = {
    lamp: "Light",
    extScene: "Scene",
    plug: "Plug",
    thermostat: "Thermostat",
    lock: "Lock",
    covering: "Blind",
    keypad: "Keypad",
  }[kind] ?? (kind ? kind : "Device");
  const parts = [what];
  const made = [device?.manufacturer, device?.model].filter((v) => typeof v === "string" && v !== "");
  if (made.length) parts.push(made.join(" "));
  if (typeof device?.gatewayName === "string" && device.gatewayName !== "") {
    parts.push(`on ${device.gatewayName}`);
  }
  if (homeControlIgnored(device)) parts.push("removed");
  return parts.join(" · ");
}

/** The references a removal clears, in the hub's fixed order. */
export function homeControlAlsoClears(device) {
  const list = device?.alsoClears;
  if (!Array.isArray(list)) return [];
  return list.filter((label) => typeof label === "string" && label !== "");
}

/** The confirm sheet's text. It always says what else goes, and says plainly
    when nothing else does. */
export function homeControlConfirmText(device) {
  const named = typeof device?.name === "string" && device.name !== "";
  const name = named ? device.name : (typeof device?.id === "string" && device.id !== "" ? device.id : "this device");
  const clears = homeControlAlsoClears(device);
  const lead = `Remove ${name} from this hub? You can add it back from this list afterwards.`;
  if (!clears.length) return `${lead} Nothing else refers to it.`;
  return `${lead} Also clears: ${clears.join(", ")}.`;
}

/** True when removing this device also removes its bridge or account entry. */
export function homeControlRemovesBridge(device) {
  return device?.gatewayLastDevice === true;
}

/** The note under the group: what a removal does, and that it now sticks
    (#504) even when the bridge reports the device again after a restart. */
export function homeControlGroupNote(devices) {
  if (!devices.length) return "";
  return (
    "These were added in the Logitech app. Removing one clears every reference to it, " +
    "including its home-control buttons and any activity step that sets it, and keeps it " +
    "removed even when its bridge reports it again after a restart. Add back brings a removed " +
    "device back; references a removal cleared stay cleared."
  );
}
