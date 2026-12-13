/* The gateway catalog, shaped like the parts of the hub's activity
   configuration the web app's views read.

   The views (remote.js, activities-home.js, devices.js and their models)
   read the hub's own resources: activityList.Activities,
   deviceList.DevicesWithFeatures and mapList.ButtonMaps. The gateway never
   passes those through; its catalog carries only names, roles, command
   names and key bindings (web-gateway/ARCHITECTURE.md, "Catalog"). This
   module rebuilds just the fields the views use from that catalog, so the
   views run unchanged:

   - activities: Id-, Name, Type, ActivityOrder, Roles (__type, DeviceId-,
     PowerOnOrder, SelectedInput.Name), in the hub's order;
   - devices: Device (Id-, Name, Manufacturer, Model, DeviceType,
     DeviceTypeDisplayName, Transport, AutoDetectedDevice.Id prefix),
     Commands (Name, IsLearned) and the power and input features (command
     names only), in the hub's order;
   - button maps: one ActivityButtonMap per family and activity, in the
     hub's MapList order, with the hard keys and on-screen buttons whose
     action sends a device command (the only actions the web app's remote
     sends; sequences and activity actions are left out, as it leaves them
     out).

   Nothing here invents data the catalog lacks: fields the views would
   read but the gateway doesn't carry (IR codes, timings, Home Assistant
   tokens, device settings) stay absent. Pure: no DOM, no network. */

const TRANSPORT_CODES = { ir: 1, bluetooth: 32, ip: 64 };
const NETWORK_PREFIXES = {
  home_assistant: "melodious-ha-",
  android_tv: "melodious-androidtv-",
  webos_tv: "melodious-webos-",
  switch2_wake: "melodious-switch2-",
  wii_power: "melodious-wii-",
  hub_bluetooth: "melodious-bt-",
};

const byHubIndex = (a, b) => (a.hubIndex ?? 0) - (b.hubIndex ?? 0);

function commandAction(target) {
  if (!target || target.kind !== "command" || !target.deviceId || !target.command) return undefined;
  return { __type: "ButtonCommandAction", "DeviceId-": String(target.deviceId), CommandName: String(target.command) };
}

function actions(names) {
  return (Array.isArray(names) ? names : []).map((name) => ({ IRCommandName: String(name) }));
}

function deviceEntry(device) {
  const raw = {
    "Id-": device.id,
    Name: device.name,
    Manufacturer: device.manufacturer ?? "",
    Model: device.model ?? "",
    DeviceType: device.deviceType ?? "",
    DeviceTypeDisplayName: device.type ?? "",
  };
  // Device.Transport is a bitmask (1 IR, 32 Bluetooth, 64 IP; upstream PR #286):
  // the catalog keeps the hub's whole value. An invalid one is left out, which
  // the web app reads as IR (the device's commands are refused all the same).
  const bits = Number.isInteger(device.transportBits) ? device.transportBits : TRANSPORT_CODES[device.transport];
  if (Number.isInteger(bits) && bits > 0) raw.Transport = bits;
  const prefix = NETWORK_PREFIXES[device.network];
  if (prefix) raw.AutoDetectedDevice = { Id: `${prefix}${device.id}` };
  const features = [];
  if (device.power) {
    features.push({
      __type: "PowerFeature",
      PowerTypeId: device.power.typeId ?? undefined,
      PowerOnActions: actions(device.power.on),
      PowerOffActions: actions(device.power.off),
      PowerToggleActions: actions(device.power.toggle),
    });
  }
  if (Array.isArray(device.inputs) && device.inputs.length) {
    features.push({
      __type: "InputFeature",
      Inputs: device.inputs.map((input) => ({
        InputName: input.name,
        InputOrder: input.order ?? 0,
        Actions: actions(input.commands),
      })),
    });
  }
  return {
    Device: raw,
    Commands: (device.commands ?? []).map((c) => ({
      Name: c.name,
      IsLearned: Boolean(c.learned),
      ...(Number.isInteger(c.transportBits) ? { TransportType: c.transportBits } : {}),
    })),
    DeviceFeatures: features,
  };
}

function activityEntry(activity) {
  return {
    "Id-": activity.id,
    Name: activity.name,
    Type: activity.type ?? undefined,
    ActivityOrder: activity.order ?? undefined,
    Roles: (activity.roles ?? []).map((role) => ({
      __type: role.role,
      "DeviceId-": role.deviceId,
      PowerOnOrder: role.powerOnOrder ?? 1,
      ...(role.input ? { SelectedInput: { Name: role.input } } : {}),
    })),
  };
}

function softButton(entry) {
  const button = {
    __type: "SoftRemoteButton",
    TextOnRemote: entry.label ?? "",
    ButtonAction: commandAction(entry.press),
    ButtonLongPressAction: commandAction(entry.longPress),
  };
  if (Number.isInteger(entry.functionGroup)) button.FunctionGroupType = entry.functionGroup;
  if (Number.isInteger(entry.slot)) button.MenuItem = { IndexInMenu: entry.slot };
  return button;
}

function buttonMaps(activity) {
  const order = Array.isArray(activity.familyOrder) && activity.familyOrder.length
    ? activity.familyOrder
    : Object.keys(activity.families ?? {});
  const maps = [];
  for (const family of order) {
    const map = activity.families?.[family];
    if (!map) continue;
    const buttons = [];
    for (const [key, binding] of Object.entries(map.keys ?? {})) {
      buttons.push({
        __type: "HardRemoteButton",
        ButtonKey: key,
        ButtonAction: commandAction(binding.press),
        ButtonLongPressAction: commandAction(binding.longPress),
        ButtonDoublePressAction: commandAction(binding.doublePress),
      });
    }
    for (const entry of [...(map.softButtons ?? []), ...(map.numberPad ?? [])]) buttons.push(softButton(entry));
    maps.push({
      __type: "ActivityButtonMap",
      "ActivityId-": activity.id,
      ButtonMapIdentifier: map.source ?? `${family}Activity${activity.id}`,
      Buttons: buttons,
    });
  }
  return maps;
}

/** The raw-shaped configuration for one catalog. Call once per catalog. */
export function configFromCatalog(catalog) {
  const activities = [...(catalog?.activities ?? [])].sort(byHubIndex);
  const devices = [...(catalog?.devices ?? [])].sort(byHubIndex);
  return {
    revision: catalog?.revision ?? null,
    catalogVersion: catalog?.catalogVersion ?? null,
    activityList: { Activities: activities.map(activityEntry) },
    deviceList: { DevicesWithFeatures: devices.map(deviceEntry) },
    mapList: { ButtonMaps: activities.flatMap(buttonMaps) },
  };
}
