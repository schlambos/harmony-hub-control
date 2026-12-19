import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  buildActivityGraph,
  draftButtonsFromMap,
  reconcileWizardButtons,
} from "../public/js/wizard-model.js";

const ACTIVITY_ID = 7001;
const CABLE_ID = 45587388;
const ONKYO_ID = 61000001;
const TV_ID = 61000002;
const BUTTON_ROWS = [
  ["VolumeUp", ONKYO_ID, "VolumeUp"],
  ["VolumeDown", ONKYO_ID, "VolumeDown"],
  ["VolumeMute", ONKYO_ID, "Mute"],
  ["ChannelUp", CABLE_ID, "ChannelUp"],
  ["ChannelDown", CABLE_ID, "ChannelDown"],
  ["DirectionUp", CABLE_ID, "DirectionUp"],
  ["DirectionDown", CABLE_ID, "DirectionDown"],
  ["DirectionLeft", CABLE_ID, "DirectionLeft"],
  ["DirectionRight", CABLE_ID, "DirectionRight"],
  ["Select", CABLE_ID, "OK"],
  ["Menu", CABLE_ID, "Menu"],
  ["Exit", CABLE_ID, "Exit"],
  ["Guide", CABLE_ID, "Guide"],
  ["Info", CABLE_ID, "Info"],
  ["Play", CABLE_ID, "Play"],
  ["Pause", CABLE_ID, "Pause"],
];

function storedButton([key, deviceId, command], index) {
  const button = {
    ButtonId: 853766350 + index,
    ButtonState: 1,
    __type: "HardRemoteButton",
    FunctionGroupType: 0,
    ButtonKey: key,
    ButtonDoublePressAction: null,
    ButtonLongPressAction: null,
    ButtonAction: {
      "DeviceId-": deviceId,
      __type: "ButtonCommandAction",
      "FunctionId-": 52 + index,
      Id: 0,
      CommandName: command,
      EventType: 1,
      Order: 0,
    },
  };
  if (deviceId === CABLE_ID) button.ExtraButtonField = { stored: key };
  return button;
}

function openActivity() {
  const roles = [
    { __type: "DisplayActivityRole", "DeviceId-": TV_ID, SelectedInput: null, PowerOnOrder: 1 },
    { __type: "VolumeActivityRole", "DeviceId-": ONKYO_ID, SelectedInput: null, PowerOnOrder: 2 },
    { __type: "ChannelChangingActivityRole", "DeviceId-": CABLE_ID, SelectedInput: null, PowerOnOrder: 3 },
  ];
  const originalMap = {
    __type: "ActivityButtonMap",
    ButtonMapIdentifier: `16414Activity${ACTIVITY_ID}`,
    "ActivityId-": ACTIVITY_ID,
    "ButtonMapId-": 9,
    "RemoteId-": 1,
    "SurfaceId-": 1,
    "ButtonMapSurfaceId-": 1,
    Buttons: BUTTON_ROWS.map(storedButton),
    Sequences: [],
  };
  const config = {
    ok: true,
    revision: "r",
    activityList: {
      Activities: [{
        "Id-": ACTIVITY_ID,
        Name: "Watch TV",
        Type: 1,
        IsTuningDefault: true,
        ActivityOrder: 0,
        Roles: roles,
        EnterActions: [],
        LeaveActions: [],
      }],
    },
    mapList: { ButtonMaps: [originalMap] },
    functionList: { FunctionMaps: [] },
    deviceList: {
      DevicesWithFeatures: [
        { Device: { "Id-": ONKYO_ID, Name: "Onkyo AV Receiver" }, Commands: [] },
        { Device: { "Id-": TV_ID, Name: "TV" }, Commands: [] },
      ],
    },
  };
  const draftRoles = roles.map((role) => ({
    deviceId: String(role["DeviceId-"]),
    roleType: role.__type,
    input: "",
    powerDelay: "",
  }));
  const devices = config.deviceList.DevicesWithFeatures.map((entry) => ({
    id: String(entry.Device["Id-"]),
    name: entry.Device.Name,
    commands: [],
  }));
  const buttons = reconcileWizardButtons(
    draftButtonsFromMap(originalMap),
    draftRoles,
    devices,
    { fillDefaults: false },
  );
  return {
    config,
    originalMap,
    draft: { name: "Watch TV", type: 1, roles: draftRoles, buttons },
  };
}

function save(opened) {
  const graph = buildActivityGraph({
    config: opened.config,
    draft: opened.draft,
    editId: String(ACTIVITY_ID),
    remotes: [],
  });
  return graph.mapList.ButtonMaps.find(
    (map) => map.ButtonMapIdentifier === `16414Activity${ACTIVITY_ID}`,
  );
}

describe("simple editor mappings whose device is missing", () => {
  it("opens all 16 mappings with their stored command names", () => {
    const opened = openActivity();
    assert.equal(opened.originalMap.Buttons.length, 16);
    assert.equal(Object.keys(opened.draft.buttons).length, 16);
    assert.equal(opened.draft.buttons.ChannelUp.deviceId, String(CABLE_ID));
    assert.equal(opened.draft.buttons.ChannelUp.command.name, "ChannelUp");
  });

  it("a no-edit save writes all 16 mappings back unchanged", () => {
    const opened = openActivity();
    const after = save(opened);
    assert.equal(after.Buttons.length, 16);
    assert.deepEqual(after.Buttons, opened.originalMap.Buttons);
    for (const before of opened.originalMap.Buttons) {
      if (before.ButtonAction["DeviceId-"] !== CABLE_ID) continue;
      const actual = after.Buttons.find((button) => button.ButtonKey === before.ButtonKey);
      assert.equal(JSON.stringify(actual), JSON.stringify(before), before.ButtonKey);
    }
  });

  it("an explicitly removed mapping is gone after save", () => {
    const opened = openActivity();
    delete opened.draft.buttons.ChannelUp;
    const after = save(opened);
    const expected = opened.originalMap.Buttons.filter((button) => button.ButtonKey !== "ChannelUp");
    assert.equal(after.Buttons.length, 15);
    assert.equal(after.Buttons.some((button) => button.ButtonKey === "ChannelUp"), false);
    assert.deepEqual(after.Buttons, expected);
  });
});
