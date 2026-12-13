/*
 * #560 (@Gazoonky, Elite, desktop app): "Save to hub" in the Advanced editor
 * did nothing — no save, nothing in the Hub log. Reproduced on main: an
 * activity role, or a button's device command, naming a device the Hub no
 * longer has stopped every Save before the POST, and the only explanation
 * was a notice at the top of the page, far from the save bar.
 *
 * The device list may only be missing devices for a while (a re-add that
 * pushed an empty set, an engine reload), so nothing removes those
 * references on its own (#565). The new editor (js/views/advanced-editor-
 * model.js) blocks Save with a typed result that lists every reference, and
 * only "Fix and save" removes them, exactly those, and saves. The view shows
 * the result next to the Save button (desktop e2e).
 */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { createModel } from "../public/js/views/advanced-editor-model.js";
import { missingDeviceReferences } from "../public/js/views/advanced-editor-rules.js";

function activityMap(activityId, mapId, identifier, buttons) {
  return {
    __type: "ActivityButtonMap",
    "ButtonMapId-": mapId,
    "ActivityId-": activityId,
    ButtonMapIdentifier: identifier,
    ButtonMapSurfaceId: 13151460,
    SurfaceId: 13151460,
    RemoteId: 12345678,
    Sequences: [],
    Buttons: buttons
  };
}

function hardButton(buttonId, buttonKey, action) {
  return {
    __type: "HardRemoteButton",
    ButtonId: buttonId,
    ButtonKey: buttonKey,
    FunctionGroupType: 4,
    ButtonState: 1,
    ButtonAction: action,
    ButtonLongPressAction: null,
    ButtonDoublePressAction: null
  };
}

function commandAction(deviceId, commandName) {
  return { __type: "ButtonCommandAction", "DeviceId-": deviceId, CommandName: commandName, "FunctionId-": 171, EventType: 1, Order: 0, Id: 0 };
}

/** Two activities. Device 222 exists; devices 999 and 888 are missing from
 *  DeviceList but are still referenced by a role, a button command, a whole
 *  device button map, a whole device function map, and a control-group
 *  function in this config. */
function configWithMissingDevices() {
  return {
    revision: "rev-1",
    activityList: {
      Activities: [{
        "Id-": 111,
        Name: "Watch TV",
        Type: 1,
        ActivityGroup: 1,
        ActivityOrder: 0,
        EnterActions: [],
        LeaveActions: [],
        Roles: [
          { __type: "DisplayActivityRole", "DeviceId-": 222, "Id-": 1001, PowerOnOrder: 1, PowerOffOrder: 1, SelectedInput: null, NextDevicePowerOnDelay: null },
          { __type: "VolumeActivityRole", "DeviceId-": 999, "Id-": 1002, PowerOnOrder: 2, PowerOffOrder: 2, SelectedInput: null, NextDevicePowerOnDelay: null }
        ]
      }, {
        "Id-": 112,
        Name: "Music",
        Type: 1,
        ActivityGroup: 3,
        ActivityOrder: 1,
        EnterActions: [],
        LeaveActions: [],
        Roles: [
          { __type: "PlayMediaActivityRole", "DeviceId-": 888, "Id-": 1003, PowerOnOrder: 1, PowerOffOrder: 1, SelectedInput: null, NextDevicePowerOnDelay: null },
          { __type: "VolumeActivityRole", "DeviceId-": 222, "Id-": 1004, PowerOnOrder: 2, PowerOffOrder: 2, SelectedInput: null, NextDevicePowerOnDelay: null }
        ]
      }]
    },
    mapList: {
      ButtonMaps: [
        activityMap(111, 555001, "16414Activity111", [
          hardButton(777001, "VolumeUp", commandAction(999, "VolumeUp")),
          hardButton(777002, "Menu", commandAction(222, "Menu"))
        ]),
        activityMap(112, 555002, "16414Activity112", [
          hardButton(777003, "Play", commandAction(888, "Play")),
          hardButton(777004, "Stop", commandAction(222, "Stop"))
        ]),
        {
          __type: "DeviceButtonMap",
          "ButtonMapId-": 555003,
          "DeviceId-": 999,
          ButtonMapIdentifier: "16417Device999",
          Sequences: [],
          Buttons: [hardButton(777005, "Tap", commandAction(999, "Tap"))]
        }
      ]
    },
    functionList: {
      FunctionMaps: [
        {
          __type: "DeviceFunctionMap",
          "DeviceId-": 999,
          UIModeName: "Functions.Device999",
          FunctionGroups: [{ Name: "Volume", Functions: [{ "DeviceId-": 999, CommandName: "VolumeUp" }] }]
        },
        {
          __type: "ActivityFunctionMap",
          "ActivityId-": 111,
          UIModeName: "Functions.UserConfigurator.111",
          FunctionGroups: [{ Name: "Volume", Functions: [{ "DeviceId-": 999, CommandName: "VolumeUp" }, { "DeviceId-": 222, CommandName: "VolumeUp" }] }]
        },
        {
          __type: "ActivityFunctionMap",
          "ActivityId-": 112,
          UIModeName: "Functions.UserConfigurator.112",
          FunctionGroups: [{ Name: "Volume", Functions: [{ "DeviceId-": 222, CommandName: "VolumeUp" }] }]
        }
      ]
    },
    deviceList: {
      DevicesWithFeatures: [{
        Device: { "Id-": 222, Name: "LG TV", Transport: 1 },
        Commands: [{ Name: "Menu", "FunctionId-": 90, CommandTypeId: "Menu" }],
        DeviceFeatures: []
      }]
    }
  };
}

function stub(config) {
  const h = { server: structuredClone(config), posts: [] };
  h.model = createModel({
    hub: {
      config: () => h.shell,
      refresh: async () => { h.shell = structuredClone(h.server); },
      reload: async () => { h.shell = structuredClone(h.server); },
    },
    api: {
      saveActivity: async (payload) => {
        h.posts.push(structuredClone(payload));
        h.server = { ...h.server, ...structuredClone(payload), revision: "rev-2" };
        return { ok: true, saved: true };
      },
    },
  });
  h.shell = structuredClone(config);
  return h;
}

const MISSING_IN_111 = ["Watch TV: the Volume job for device 999", "Watch TV: VolumeUp (VolumeUp) on device 999"];

describe("#560: Advanced editor Save with a device the Hub no longer has", () => {
  it("opening changes nothing", () => {
    const h = stub(configWithMissingDevices());
    h.model.open(111);
    assert.equal(h.model.dirty(), false);
    assert.deepEqual(h.model.draft.activity.Roles.map((r) => r["DeviceId-"]), [222, 999]);
  });

  it("the scan lists every missing reference, across the whole setup", () => {
    const refs = missingDeviceReferences(configWithMissingDevices());
    for (const want of [...MISSING_IN_111, "Music: the PlayMedia job for device 888", "Music: Play (Play) on device 888",
      "16417Device999: button map 16417Device999 for device 999", "Control groups of device 999", "Watch TV: “Volume” on device 999"]) {
      assert.ok(refs.includes(want), `${want} in ${refs.join(" | ")}`);
    }
    assert.equal(refs.length, 7);
  });

  it("Save is blocked with the full list, and nothing is sent", async () => {
    const h = stub(configWithMissingDevices());
    h.model.open(111);
    const r = await h.model.save();
    assert.equal(r.kind, "blocked");
    assert.match(r.reason, /device the hub no longer has/);
    const plan = r.plans.find((p) => p.id === "missing-devices");
    assert.equal(plan.changes.length, 8, "7 references and the note about emptied buttons");
    assert.equal(plan.other, true, "it touches other activities, so the view asks");
    assert.equal(h.posts.length, 0);
  });

  it("cancelling (not pressing Fix and save) leaves the draft and the hub byte-identical", async () => {
    const h = stub(configWithMissingDevices());
    h.model.open(111);
    const before = JSON.stringify(h.model.draft);
    await h.model.save();
    assert.equal(JSON.stringify(h.model.draft), before);
    assert.deepEqual(h.server, configWithMissingDevices());
  });

  it("Fix and save removes exactly the listed references, then saves and advances the revision", async () => {
    const h = stub(configWithMissingDevices());
    h.model.open(111);
    const r = await h.model.save();
    const done = await h.model.save({ fixes: r.plans.map((p) => p.id) });
    assert.equal(done.kind, "saved");
    assert.equal(done.revision, "rev-2");
    const sent = h.posts[0];
    assert.equal(/"DeviceId-":(999|888)\b/.test(JSON.stringify(sent)), false);
    assert.deepEqual(sent.activityList.Activities.map((a) => a.Roles.map((x) => x["DeviceId-"])), [[222], [222]]);
    const map111 = sent.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16414Activity111");
    assert.deepEqual(map111.Buttons.map((b) => b.ButtonKey), ["Menu"], "the emptied VolumeUp button goes; Menu stays");
    assert.equal(sent.mapList.ButtonMaps.some((m) => m.ButtonMapIdentifier === "16417Device999"), false);
    assert.deepEqual(sent.functionList.FunctionMaps.map((m) => m.__type), ["ActivityFunctionMap", "ActivityFunctionMap"]);
    assert.equal(h.model.dirty(), false);
  });

  it("a Save that can't proceed for another reason says why (a typed result, never nothing)", async () => {
    const config = configWithMissingDevices();
    config.activityList.Activities[1].Roles = config.activityList.Activities[1].Roles.filter((x) => x["DeviceId-"] === 222);
    const h = stub(config);
    h.model.open(111);
    h.model.apply((d) => { d.activity.Name = "music"; });
    const r = await h.model.save();
    assert.equal(r.kind, "blocked");
    assert.ok(r.issues.some((i) => i.rule === "name"));
  });

  it("Save with nothing loaded says so instead of doing nothing", async () => {
    const h = stub(configWithMissingDevices());
    const r = await h.model.save();
    assert.deepEqual(r, { kind: "error", message: "No activity is open." });
  });
});
