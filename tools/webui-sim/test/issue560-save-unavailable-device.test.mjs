/*
 * #560 (@Gazoonky, Elite, desktop app): "Save to hub" in the Advanced editor
 * did nothing — no save, nothing in the Hub log. The reporter had made
 * changes in the Advanced editor that only saved when re-saved from the
 * basic editor.
 *
 * Reproduced on main: an activity role — or a button's device command —
 * naming a device the Hub no longer has (deleted device, removed Home
 * Assistant device) survived reconcileActivityMaps. Every Save then died
 * in validateGraph ("references unavailable device …") before the POST,
 * so the Hub logged nothing, and the only explanation was the notice at
 * the top of the page, far from the save bar.
 *
 * The first PR #565 fix made reconcile silently drop those references.
 * That is dangerous: the device list may only be missing devices
 * temporarily (a hub/HA re-add that pushed an empty set, a list read
 * mid-push, an engine reload), and one innocent Save would then delete
 * them from the whole configuration for good. So now reconcile never
 * removes missing-device references. A blocked Save lists every missing
 * device and where it is used, in both the notice and the save bar, and
 * offers one button — "Remove these references and save" — which is the
 * only path that strips them. Cancelling (never pressing it) changes
 * nothing. Every other Save failure is still shown in both places, with
 * the save buttons re-enabled.
 */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";

const source = readFileSync(new URL("../../../payload/web/activity-ui.js", import.meta.url), "utf8");

function makeEl() {
  return {
    textContent: "",
    className: "",
    innerHTML: "",
    value: "",
    disabled: false,
    hidden: true,
    style: {},
    dataset: {},
    classList: { toggle() {}, add() {}, remove() {}, contains: () => false },
    querySelector: () => makeEl(),
    querySelectorAll: () => [],
    appendChild() {},
    setAttribute() {},
    addEventListener() {},
    click() {},
    closest: () => null,
    focus() {},
  };
}

function loadHarness(fetchImpl) {
  const els = {};
  const context = {
    __HARMONY_ACTIVITY_TEST__: {},
    document: {
      getElementById: (id) => (els[id] ??= makeEl()),
      querySelectorAll: () => [],
      querySelector: () => makeEl(),
      createElement: () => makeEl(),
    },
    window: { addEventListener() {}, setTimeout: () => 0, confirm: () => true },
    location: { hash: "" },
    fetch: fetchImpl,
    setTimeout,
    clearTimeout,
  };
  vm.createContext(context);
  vm.runInContext(source, context, { filename: "activity-ui.js" });
  return { api: context.__HARMONY_ACTIVITY_TEST__.api, els };
}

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

function saveFetchHarness(config, posts) {
  return async (path, opts) => {
    if (path === "/api/activity-save") {
      posts.push(JSON.parse(opts.body));
      return { ok: true, status: 200, text: async () => JSON.stringify({ ok: true, saved: true, revision: "rev-2" }) };
    }
    if (path === "/api/activity-config") {
      const savedConfig = structuredClone(config);
      savedConfig.revision = "rev-2";
      return { ok: true, status: 200, text: async () => JSON.stringify({ ok: true, ...savedConfig }) };
    }
    if (path === "/api/activity-state") {
      return { ok: true, status: 200, text: async () => JSON.stringify({ ok: true, reply: '{"result":"-1"}' }) };
    }
    return { ok: true, status: 200, text: async () => "{}" };
  };
}

describe("#560: Advanced editor Save with a device the Hub no longer has", () => {
  it("reconcile never removes missing-device references", () => {
    const { api } = loadHarness(async () => { throw new Error("unused"); });
    const config = configWithMissingDevices();
    api.state.config = config;
    api.state.selectedId = "111";
    const repair = api.reconcileActivityMaps();
    assert.equal(repair.removedDeviceRoles, undefined, "reconcile reports no device-role stripping");
    assert.equal(repair.clearedDeviceActions, undefined, "reconcile reports no device-action stripping");
    assert.deepEqual(
      config.activityList.Activities[0].Roles.map((r) => String(r["DeviceId-"])),
      ["222", "999"],
      "the missing-device role survives reconcile"
    );
    assert.deepEqual(
      config.activityList.Activities[1].Roles.map((r) => String(r["DeviceId-"])),
      ["888", "222"],
      "the other activity's missing-device role survives reconcile"
    );
    const volumeUp = config.mapList.ButtonMaps[0].Buttons.find((b) => b.ButtonKey === "VolumeUp");
    assert.equal(volumeUp.ButtonAction["DeviceId-"], 999, "the missing-device button command survives reconcile");
    assert.ok(
      config.mapList.ButtonMaps.some((m) => m.__type === "DeviceButtonMap" && String(m["DeviceId-"]) === "999"),
      "the missing device's button map survives reconcile"
    );
    assert.ok(
      config.functionList.FunctionMaps.some((m) => m.__type === "DeviceFunctionMap" && String(m["DeviceId-"]) === "999"),
      "the missing device's function map survives reconcile"
    );
    const functions = config.functionList.FunctionMaps
      .find((m) => m.__type === "ActivityFunctionMap" && String(m["ActivityId-"]) === "111")
      .FunctionGroups[0].Functions;
    assert.deepEqual(functions.map((f) => String(f["DeviceId-"])), ["999", "222"], "missing-device functions survive reconcile");
  });

  it("the scan lists every missing reference, and removal removes exactly those", () => {
    const { api } = loadHarness(async () => { throw new Error("unused"); });
    const config = configWithMissingDevices();
    api.state.config = config;
    api.state.selectedId = "111";
    const found = api.findUnavailableDeviceReferences();
    assert.deepEqual(
      [...found.map((r) => [r.kind, r.deviceId])],
      [
        ["role", "999"],
        ["role", "888"],
        ["buttonAction", "999"],
        ["buttonAction", "888"],
        ["buttonMap", "999"],
        ["functionMap", "999"],
        ["function", "999"]
      ]
    );
    const removed = api.removeUnavailableDeviceReferences();
    assert.deepEqual(
      [...removed.map((r) => [r.kind, r.deviceId, r.description])],
      [...found.map((r) => [r.kind, r.deviceId, r.description])],
      "removal returns exactly the listed references"
    );
    assert.equal(api.findUnavailableDeviceReferences().length, 0, "nothing missing remains after removal");
    assert.deepEqual(config.activityList.Activities[0].Roles.map((r) => String(r["DeviceId-"])), ["222"]);
    assert.deepEqual(config.activityList.Activities[1].Roles.map((r) => String(r["DeviceId-"])), ["222"]);
    const menu = config.mapList.ButtonMaps[0].Buttons.find((b) => b.ButtonKey === "Menu");
    assert.equal(menu.ButtonAction["DeviceId-"], 222, "present-device references are untouched");
    assert.ok(!config.mapList.ButtonMaps.some((m) => m.__type === "DeviceButtonMap"), "the missing device button map is gone");
    assert.ok(!config.functionList.FunctionMaps.some((m) => m.__type === "DeviceFunctionMap"), "the missing device function map is gone");
    const functions = config.functionList.FunctionMaps
      .find((m) => m.__type === "ActivityFunctionMap" && String(m["ActivityId-"]) === "111")
      .FunctionGroups[0].Functions;
    assert.deepEqual(functions.map((f) => String(f["DeviceId-"])), ["222"], "only the missing-device function was removed");
  });

  it("Save with a missing device is blocked with the full list, and nothing changes", async () => {
    const posts = [];
    const config = configWithMissingDevices();
    const { api, els } = loadHarness(saveFetchHarness(config, posts));
    api.state.config = config;
    api.state.revision = "rev-1";
    api.state.selectedId = "111";
    const before = JSON.stringify(config);
    await api.saveActivities(false);
    await api.saveActivities(true);
    assert.deepEqual(posts, [], "nothing is sent while missing devices block the save");
    assert.equal(JSON.stringify(config), before, "the config is byte-identical after a blocked save");
    for (const [where, text] of [["notice", els.activityNotice.textContent], ["save bar", els.activitySaveState.textContent]]) {
      assert.match(text, /Save blocked/, `${where} says the save is blocked`);
      assert.match(text, /device 999/, `${where} names missing device 999`);
      assert.match(text, /Watch TV/, `${where} says where device 999 is used`);
      assert.match(text, /VolumeActivityRole/, `${where} names the role using device 999`);
      assert.match(text, /VolumeUp/, `${where} names the button using device 999`);
      assert.match(text, /device 888/, `${where} names missing device 888`);
      assert.match(text, /Music/, `${where} says where device 888 is used`);
      assert.match(text, /PlayMediaActivityRole/, `${where} names the role using device 888`);
      assert.match(text, /can be removed/, `${where} says the references can be removed`);
      assert.match(text, /Remove these references and save/, `${where} offers the removal button by name`);
    }
    assert.equal(els.activityRemoveMissingSave.hidden, false, "the removal button is offered");
    assert.equal(els.activitySave.disabled, false, "Save is re-enabled so the block can be re-read");
    assert.equal(els.activitySaveSync.disabled, false, "Save & refresh is re-enabled");
  });

  it("cancelling a blocked save leaves the config byte-identical", async () => {
    const posts = [];
    const config = configWithMissingDevices();
    const { api, els } = loadHarness(saveFetchHarness(config, posts));
    api.state.config = config;
    api.state.revision = "rev-1";
    api.state.selectedId = "111";
    const before = JSON.stringify(config);
    await api.saveActivities(false);
    // The user reads the list and cancels: they simply never press
    // "Remove these references and save".
    assert.equal(els.activityRemoveMissingSave.hidden, false, "removal was offered, not taken");
    assert.deepEqual(posts, [], "cancelling sends nothing");
    assert.equal(JSON.stringify(config), before, "cancelling changes nothing");
  });

  it("confirming removes exactly the listed references, then saves and advances the revision", async () => {
    const posts = [];
    const config = configWithMissingDevices();
    const { api, els } = loadHarness(saveFetchHarness(config, posts));
    api.state.config = config;
    api.state.revision = "rev-1";
    api.state.selectedId = "111";
    await api.saveActivities(false);
    assert.deepEqual(posts, [], "the first Save is blocked");
    await api.removeMissingDeviceReferencesAndSave();
    assert.equal(posts.length, 1, "confirming POSTs /api/activity-save");
    assert.equal(posts[0].baseRevision, "rev-1");
    assert.equal(api.state.revision, "rev-2", "the saved revision is adopted");
    assert.deepEqual(
      posts[0].activityList.Activities[0].Roles.map((r) => String(r["DeviceId-"])),
      ["222"],
      "the listed Watch TV role was removed before saving"
    );
    assert.deepEqual(
      posts[0].activityList.Activities[1].Roles.map((r) => String(r["DeviceId-"])),
      ["222"],
      "the listed Music role was removed before saving"
    );
    const savedText = JSON.stringify(posts[0]);
    assert.ok(!/"DeviceId-":\s*(999|888)\b/.test(savedText), "no reference to a missing device is saved");
    assert.ok(!posts[0].mapList.ButtonMaps.some((m) => m.__type === "DeviceButtonMap"), "the listed device button map was removed");
    const menu = posts[0].mapList.ButtonMaps[0].Buttons.find((b) => b.ButtonKey === "Menu");
    assert.equal(menu.ButtonAction.CommandName, "Menu", "present-device buttons are untouched");
    assert.equal(els.activityRemoveMissingSave.hidden, true, "the removal offer is withdrawn after confirming");
  });

  it("a Save that cannot proceed for other reasons says why in the notice and the save bar, and re-enables the buttons", async () => {
    const posts = [];
    const config = configWithMissingDevices();
    // No missing-device references here, so validation proper runs and
    // rejects the duplicated activity name.
    config.activityList.Activities = config.activityList.Activities.map((a) => ({
      ...a,
      Roles: a.Roles.filter((r) => String(r["DeviceId-"]) === "222")
    }));
    config.activityList.Activities[1].Name = "Watch TV";
    config.mapList.ButtonMaps = config.mapList.ButtonMaps.filter((m) => m.__type === "ActivityButtonMap");
    config.mapList.ButtonMaps.forEach((m) => {
      m.Buttons = m.Buttons.filter((b) => String(b.ButtonAction["DeviceId-"]) === "222");
    });
    config.functionList.FunctionMaps = config.functionList.FunctionMaps
      .filter((m) => m.__type === "ActivityFunctionMap")
      .map((m) => ({
        ...m,
        FunctionGroups: m.FunctionGroups.map((g) => ({
          ...g,
          Functions: g.Functions.filter((f) => String(f["DeviceId-"]) === "222")
        }))
      }));
    const { api, els } = loadHarness(async (path) => {
      if (path === "/api/activity-save") posts.push(path);
      return { ok: true, status: 200, text: async () => "{}" };
    });
    api.state.config = config;
    api.state.revision = "rev-1";
    api.state.selectedId = "111";
    await api.saveActivities(false);
    assert.deepEqual(posts, [], "nothing is sent when validation fails");
    assert.match(els.activityNotice.textContent, /Save failed: Activity name “Watch TV” is duplicated\./);
    assert.equal(els.activitySaveState.textContent, els.activityNotice.textContent);
    assert.equal(els.activitySave.disabled, false);
    assert.equal(els.activitySaveSync.disabled, false);
    assert.equal(els.activityRemoveMissingSave.hidden, true, "no removal is offered for a non-device failure");
  });

  it("Save with nothing loaded says so instead of doing nothing", async () => {
    const { api, els } = loadHarness(async () => { throw new Error("must not fetch"); });
    api.state.config = null;
    await api.saveActivities(false);
    assert.match(els.activityNotice.textContent, /Save failed: activity resources are not loaded yet/);
    assert.match(els.activitySaveState.textContent, /Save failed: activity resources are not loaded yet/);
  });
});
