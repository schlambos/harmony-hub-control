import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import {
  BUTTON_SOURCE,
  buildActivityGraph,
  draftButtonsFromMap,
  padButtonsFromMap,
  reconcileWizardButtons,
} from "../public/js/wizard-model.js";

const ACTIVITY_ID = 100;
const DEVICE_ID = 10;

function hardButton(key, command, functionId, buttonId, group = 0) {
  return {
    ButtonId: buttonId,
    __type: "HardRemoteButton",
    ButtonAction: {
      "DeviceId-": DEVICE_ID,
      __type: "ButtonCommandAction",
      "FunctionId-": functionId,
      Order: 0,
      CommandName: command,
      EventType: 1,
      Id: 0,
    },
    ButtonDoublePressAction: null,
    FunctionGroupType: group,
    ButtonState: 1,
    ButtonKey: key,
    ButtonLongPressAction: null,
  };
}

function padButton(label, slot, command, functionId, buttonId) {
  return {
    FunctionGroupType: 2,
    ButtonImageKey: null,
    "ImageId-": 0,
    MenuItem: { IndexInMenu: slot, MenuName: `Activity.${ACTIVITY_ID}` },
    ButtonId: buttonId,
    ButtonState: 1,
    ButtonAction: {
      "DeviceId-": DEVICE_ID,
      __type: "ButtonCommandAction",
      "FunctionId-": functionId,
      Order: 0,
      CommandName: command,
      EventType: 0,
      Id: 0,
    },
    TextOnRemote: label,
    __type: "SoftRemoteButton",
    ButtonImagePath: null,
    ButtonDoublePressAction: null,
    ButtonLongPressAction: null,
  };
}

function padDigits() {
  return [
    padButton("1", 0, "1", 21, 3001),
    padButton("2", 1, "2", 22, 3002),
    padButton("3", 2, "3", 23, 3003),
    padButton("4", 3, "4", 24, 3004),
    padButton("5", 4, "5", 25, 3005),
    padButton("6", 5, "6", 26, 3006),
    padButton("7", 6, "7", 27, 3007),
    padButton("8", 7, "8", 28, 3008),
    padButton("9", 8, "9", 29, 3009),
    padButton("NumberPlus", 9, ".", 30, 3010),
    padButton("0", 10, "0", 20, 3011),
  ];
}

function makeConfig({ hardDigits = false } = {}) {
  const smartButtons = [
    hardButton("VolumeUp", "VolumeUp", 1, 2001),
    hardButton("VolumeDown", "VolumeDown", 2, 2002),
    hardButton("Menu", "Menu", 3, 2003),
  ];
  if (hardDigits) {
    smartButtons.push(
      hardButton("Number1", "1", 11, 2101, 2),
      hardButton("Number2", "2", 12, 2102, 2),
      hardButton("Number0", "0", 10, 2110, 2),
    );
  }
  return {
    ok: true,
    revision: "r",
    activityList: {
      Activities: [{
        "Id-": ACTIVITY_ID,
        Name: "Watch TV",
        ActivityDisplayName: "Watch TV",
        Type: 1,
        ActivityOrder: 0,
        Roles: [
          { __type: "DisplayActivityRole", "DeviceId-": DEVICE_ID, "Id-": 9001, PowerOnOrder: 1, PowerOffOrder: 1, SelectedInput: null, NextDevicePowerOnDelay: null },
          { __type: "ChannelChangingActivityRole", "DeviceId-": DEVICE_ID, "Id-": 9002, PowerOnOrder: 1, PowerOffOrder: 1, SelectedInput: null, NextDevicePowerOnDelay: null },
        ],
        EnterActions: [],
        LeaveActions: [],
      }],
    },
    mapList: {
      ButtonMaps: [
        {
          "ButtonMapId-": 5001,
          "ActivityId-": ACTIVITY_ID,
          Buttons: smartButtons,
          "ButtonMapSurfaceId-": 7001,
          "RemoteId-": 8001,
          __type: "ActivityButtonMap",
          ButtonMapIdentifier: `16414Activity${ACTIVITY_ID}`,
          DateModified: "/Date(0+0000)/",
          Sequences: [],
          "SurfaceId-": 7001,
        },
        {
          "ButtonMapId-": 5002,
          "ActivityId-": ACTIVITY_ID,
          Buttons: [
            hardButton("VolumeUp", "VolumeUp", 1, 4001),
            hardButton("VolumeDown", "VolumeDown", 2, 4002),
            hardButton("Menu", "Menu", 3, 4003),
            ...padDigits(),
            {
              FunctionGroupType: 0,
              ButtonImageKey: null,
              "ImageId-": 0,
              MenuItem: { IndexInMenu: 0, MenuName: `Activity.${ACTIVITY_ID}` },
              ButtonId: 3020,
              ButtonState: 1,
              ButtonAction: {
                "DeviceId-": DEVICE_ID, __type: "ButtonCommandAction", "FunctionId-": 40, Order: 0, CommandName: "Aspect", EventType: 0, Id: 0,
              },
              TextOnRemote: "Aspect",
              __type: "SoftRemoteButton",
              ButtonImagePath: null,
              ButtonDoublePressAction: null,
              ButtonLongPressAction: null,
            },
          ],
          "ButtonMapSurfaceId-": 7101,
          "RemoteId-": 8002,
          __type: "ActivityButtonMap",
          ButtonMapIdentifier: `16417Activity${ACTIVITY_ID}`,
          DateModified: "/Date(0+0000)/",
          Sequences: [],
          "SurfaceId-": 7101,
        },
        {
          "ButtonMapId-": 5003,
          "ActivityId-": ACTIVITY_ID,
          Buttons: [
            hardButton("VolumeUp", "VolumeUp", 1, 6001),
            hardButton("VolumeDown", "VolumeDown", 2, 6002),
            hardButton("Menu", "Menu", 3, 6003),
            hardButton("Number1", "1", 11, 6101, 2),
          ],
          "ButtonMapSurfaceId-": 7201,
          "RemoteId-": 8003,
          __type: "ActivityButtonMap",
          ButtonMapIdentifier: `16422Activity${ACTIVITY_ID}`,
          DateModified: "/Date(0+0000)/",
          Sequences: [],
          "SurfaceId-": 7201,
        },
      ],
    },
    functionList: {
      FunctionMaps: [{ __type: "ActivityFunctionMap", "ActivityId-": ACTIVITY_ID, UIModeName: "Functions.UserConfigurator.100", FunctionGroups: [] }],
    },
    deviceList: {
      DevicesWithFeatures: [
        { Device: { "Id-": DEVICE_ID, Name: "Cable box" }, Commands: [] },
      ],
    },
  };
}

const draftRoles = [
  { deviceId: String(DEVICE_ID), roleType: "DisplayActivityRole", input: "", powerDelay: "" },
  { deviceId: String(DEVICE_ID), roleType: "ChannelChangingActivityRole", input: "", powerDelay: "" },
];
const devices = [{ id: String(DEVICE_ID), name: "Cable box", commands: [] }];

/* The wizard's draftFrom steps, replayed on the model as in
   wizard-missing-device.test.mjs: opened map first, pad fill when the
   opened map has no digits, then reconcile with fillDefaults off. */
function openDraft(config) {
  const maps = config.mapList.ButtonMaps.filter((m) => String(m["ActivityId-"]) === String(ACTIVITY_ID));
  const surface = maps.find((m) => /^16414Activity/.test(String(m?.ButtonMapIdentifier ?? ""))) ?? maps[0];
  const buttons = { ...draftButtonsFromMap(surface) };
  if (!Object.keys(buttons).some((k) => /^Number\d$/.test(k))) {
    const touch = maps.find((m) => /^16417Activity/.test(String(m?.ButtonMapIdentifier ?? "")));
    for (const [key, mapping] of Object.entries(padButtonsFromMap(touch))) {
      if (!buttons[key]) buttons[key] = mapping;
    }
  }
  return reconcileWizardButtons(buttons, draftRoles, devices, { fillDefaults: false });
}

function saveDraft(config, buttons) {
  const realNow = Date.now;
  Date.now = () => 0;
  try {
    return buildActivityGraph({
      config,
      draft: { name: "Watch TV", type: 1, roles: draftRoles, buttons, enterSteps: [], leaveSteps: [] },
      editId: String(ACTIVITY_ID),
      remotes: [],
    });
  } finally {
    Date.now = realNow;
  }
}

function mapById(graph, identifier) {
  return graph.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === identifier);
}

describe("number buttons that live on the screen remote's pad", () => {
  it("padButtonsFromMap reads only the FunctionGroupType 2 pad entries", () => {
    const config = makeConfig();
    const touch = config.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${ACTIVITY_ID}`);
    const buttons = padButtonsFromMap(touch);
    assert.deepEqual(Object.keys(buttons), [
      "Number1", "Number2", "Number3", "Number4", "Number5", "Number6",
      "Number7", "Number8", "Number9", "NumberPlus", "Number0",
    ]);
    assert.equal(buttons.Number1.command.name, "1");
    assert.equal(buttons.Number1.deviceId, String(DEVICE_ID));
    assert.equal(buttons.NumberPlus.command.name, ".");
    assert.equal(buttons.Number0.command.name, "0");
    assert.equal(buttons.Number1.source, BUTTON_SOURCE.pad);
  });

  it("shows pad digits as set when the opened map has no digits", () => {
    const buttons = openDraft(makeConfig());
    for (const digit of ["1", "2", "3", "4", "5", "6", "7", "8", "9", "0"]) {
      assert.equal(buttons[`Number${digit}`]?.command?.name, digit, `Number${digit}`);
      assert.equal(buttons[`Number${digit}`]?.source, BUTTON_SOURCE.pad, `Number${digit}`);
    }
    assert.equal(buttons.NumberPlus?.command?.name, ".");
    assert.equal(buttons.VolumeUp?.command?.name, "VolumeUp");
    assert.equal(buttons.VolumeUp?.source, BUTTON_SOURCE.existing);
  });

  it("wizard.js fills the draft from the 16417 pad", () => {
    const src = readFileSync(new URL("../public/js/views/wizard.js", import.meta.url), "utf8");
    assert.match(src, /padButtonsFromMap/);
    assert.match(src, /16417Activity/);
  });

  it("a no-edit save leaves all three maps byte-identical and writes no hard digits", () => {
    const config = makeConfig();
    const before = new Map(config.mapList.ButtonMaps.map((m) => [m.ButtonMapIdentifier, JSON.stringify(m)]));
    const graph = saveDraft(config, openDraft(config));
    for (const identifier of [`16414Activity${ACTIVITY_ID}`, `16417Activity${ACTIVITY_ID}`, `16422Activity${ACTIVITY_ID}`]) {
      assert.equal(JSON.stringify(mapById(graph, identifier)), before.get(identifier), identifier);
    }
    const smart = mapById(graph, `16414Activity${ACTIVITY_ID}`);
    assert.equal(smart.Buttons.some((b) => /^Number/.test(String(b.ButtonKey ?? ""))), false);
  });

  it("real hard-key digits show exactly as before and the pad adds nothing", () => {
    const config = makeConfig({ hardDigits: true });
    const buttons = openDraft(config);
    assert.equal(buttons.Number1?.source, BUTTON_SOURCE.existing);
    assert.equal(buttons.Number1?.command?.name, "1");
    assert.equal(buttons.Number1?.command?.functionId, 11);
    assert.equal(buttons.Number2?.command?.functionId, 12);
    assert.equal(buttons.Number0?.command?.functionId, 10);
    assert.equal(buttons.Number3, undefined);
    assert.equal(buttons.NumberPlus, undefined);

    const before = new Map(config.mapList.ButtonMaps.map((m) => [m.ButtonMapIdentifier, JSON.stringify(m)]));
    const graph = saveDraft(config, buttons);
    for (const identifier of [`16414Activity${ACTIVITY_ID}`, `16417Activity${ACTIVITY_ID}`, `16422Activity${ACTIVITY_ID}`]) {
      assert.equal(JSON.stringify(mapById(graph, identifier)), before.get(identifier), identifier);
    }
  });
});
