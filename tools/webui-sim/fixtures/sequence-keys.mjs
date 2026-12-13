/* The activity-config fixture with the key assignments of #547, #548 and
   #542: a sequence ("Fix PC", SequenceId 1726010) that a key holds, runs on
   press, or only holds, on both the Smart Control's and the Touch's map.
   Shared by the sim tests and by the screenshot recipe in
   docs/MELODIOUS_WEB_UI.md; nothing here is loaded by the sim itself. */

import { readFileSync } from "node:fs";

export const ACTIVITY = "48113644";
export const SEQUENCE_ID = 1726010;
export const SEQUENCE_NAME = "Fix PC";
/** The device the keys' commands belong to ("NVIDIA Game Console"). */
export const DEVICE = "66690268";

const baseUrl = new URL("./activity-config.json", import.meta.url);

/** @vtraveller's "Fix PC" as it is stored (#547): two commands. */
export function fixPcSequence() {
  return {
    Actions: [
      { "DeviceId-": Number(DEVICE), __type: "ButtonCommandAction", "FunctionId-": 0, Order: 2, CommandName: "Exit", EventType: 0, Id: 7366340 },
      { "DeviceId-": Number(DEVICE), __type: "ButtonCommandAction", "FunctionId-": 0, Order: 3, CommandName: "InputHdmi2", EventType: 0, Id: 7366341 },
    ],
    Name: SEQUENCE_NAME,
    SequenceId: SEQUENCE_ID,
  };
}

export const runsFixPc = (eventType) => ({
  __type: "ButtonSequenceAction",
  Order: 0,
  Id: 0,
  EventType: eventType,
  SequenceId: SEQUENCE_ID,
});

const commandF = () => ({
  "DeviceId-": Number(DEVICE),
  __type: "ButtonCommandAction",
  "FunctionId-": 0,
  Order: 0,
  CommandName: "F",
  EventType: 1,
  Id: 0,
});

const hardKey = (buttonId, buttonKey, { press = null, hold = null, double = null } = {}) => ({
  ButtonId: buttonId,
  __type: "HardRemoteButton",
  ButtonAction: press,
  ButtonDoublePressAction: double,
  FunctionGroupType: 0,
  ButtonState: 1,
  ButtonKey: buttonKey,
  ButtonLongPressAction: hold,
});

/** The keys of the reports, in the order the reporters name them. */
export function sequenceKeys() {
  return [
    // #547 / #548: a press that sends F and a long press that runs "Fix PC".
    hardKey(1703248862, "Exit", { press: commandF(), hold: runsFixPc(2) }),
    // #542: Red runs the sequence on a press, Yellow only on a hold.
    hardKey(1703248863, "Red", { press: runsFixPc(1) }),
    hardKey(1703248864, "Yellow", { hold: runsFixPc(2) }),
    // A double press that runs it.
    hardKey(1703248865, "Blue", { press: commandF(), double: runsFixPc(3) }),
  ];
}

const KEYS = ["Exit", "Red", "Yellow", "Blue"];
/** Commands the reporters' device has and the shared fixture's does not. */
const LEARNED = ["F", "Exit", "InputHdmi2"];

/** A copy of the fixture whose activity 48113644 has those keys on every map. */
export function sequenceKeysConfig() {
  const config = JSON.parse(readFileSync(baseUrl, "utf8"));
  const device = config.deviceList.DevicesWithFeatures.find((entry) => String(entry.Device["Id-"]) === DEVICE);
  LEARNED.forEach((name, i) => {
    if (device.Commands.some((c) => c.Name === name)) return;
    device.Commands.push({ ...device.Commands[0], Name: name, CommandTypeId: name, "FunctionId-": 9100 + i, "Id-": 2199100 + i });
  });
  for (const map of config.mapList.ButtonMaps) {
    if (String(map["ActivityId-"]) !== ACTIVITY) continue;
    if (!/^1641[47]Activity/.test(map.ButtonMapIdentifier)) continue;
    map.Buttons = (map.Buttons ?? []).filter((b) => !KEYS.includes(b.ButtonKey));
    map.Buttons.push(...sequenceKeys());
    map.Sequences = [...(map.Sequences ?? []), fixPcSequence()];
  }
  return config;
}

/** The same, with names as long as the ones that were cut off in #546. */
export function longNamesConfig() {
  const config = sequenceKeysConfig();
  const names = new Map([
    ["48113644", "Nintendo Switch 2 · Play a game"],
    ["48113650", "PC (49\") Watch TV in the living room"],
    ["51908793", "PlayStation 5 · Play a game with friends"],
  ]);
  for (const activity of config.activityList.Activities) {
    const name = names.get(String(activity["Id-"]));
    if (!name) continue;
    activity.Name = name;
    activity.ActivityDisplayName = name;
  }
  for (const entry of config.deviceList.DevicesWithFeatures) {
    if (String(entry.Device["Id-"]) === DEVICE) entry.Device.Label = "NVIDIA Game Console in the living room";
  }
  return config;
}
