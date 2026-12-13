/*
 * #560 (@Gazoonky, Elite, desktop app): "Save to hub" in the Advanced editor
 * did nothing — no save, nothing in the Hub log. The reporter had made
 * changes in the Advanced editor that only saved when re-saved from the
 * basic editor.
 *
 * Reproduced on main (the #556 editor changes did not touch the save path,
 * and rc3's saveActivities is identical): an activity role — or a button's
 * device command — naming a device the Hub no longer has (deleted device,
 * removed Home Assistant device) survived reconcileActivityMaps, which
 * already removes stale maps and function maps for missing devices. Every
 * Save then died in validateGraph ("references unavailable device …")
 * before the POST, so the Hub logged nothing, and the only explanation was
 * the notice at the top of the page, far from the save bar.
 *
 * The fix: reconcile drops roles and clears button commands for devices
 * the Hub no longer has (and says so in the repair notice), and every Save
 * failure is also written to the save bar state where the user clicked.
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

/** One activity whose volume role and one button command name device 999,
 *  which the Hub's DeviceList no longer contains. */
function configWithMissingDevice() {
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
      }]
    },
    mapList: {
      ButtonMaps: [{
        __type: "ActivityButtonMap",
        "ButtonMapId-": 555001,
        "ActivityId-": 111,
        ButtonMapIdentifier: "16414Activity111",
        ButtonMapSurfaceId: 13151460,
        SurfaceId: 13151460,
        RemoteId: 12345678,
        Sequences: [],
        Buttons: [
          {
            __type: "HardRemoteButton",
            ButtonId: 777001,
            ButtonKey: "VolumeUp",
            FunctionGroupType: 4,
            ButtonState: 1,
            ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 999, CommandName: "VolumeUp", "FunctionId-": 171, EventType: 1, Order: 0, Id: 0 },
            ButtonLongPressAction: null,
            ButtonDoublePressAction: null
          },
          {
            __type: "HardRemoteButton",
            ButtonId: 777002,
            ButtonKey: "Menu",
            FunctionGroupType: 0,
            ButtonState: 1,
            ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 222, CommandName: "Menu", "FunctionId-": 90, EventType: 1, Order: 0, Id: 0 },
            ButtonLongPressAction: null,
            ButtonDoublePressAction: null
          }
        ]
      }]
    },
    functionList: { FunctionMaps: [] },
    deviceList: {
      DevicesWithFeatures: [{
        Device: { "Id-": 222, Name: "LG TV", Transport: 1 },
        Commands: [{ Name: "Menu", "FunctionId-": 90, CommandTypeId: "Menu" }],
        DeviceFeatures: []
      }]
    }
  };
}

describe("#560: Advanced editor Save with a device the Hub no longer has", () => {
  it("reconcile drops the missing-device role and clears its button command", () => {
    const { api } = loadHarness(async () => { throw new Error("unused"); });
    const config = configWithMissingDevice();
    api.state.config = config;
    api.state.selectedId = "111";
    const repair = api.reconcileActivityMaps();
    assert.equal(repair.removedDeviceRoles.length, 1);
    assert.equal(repair.removedDeviceRoles[0].deviceId, "999");
    assert.equal(repair.removedDeviceRoles[0].roleType, "VolumeActivityRole");
    assert.equal(repair.clearedDeviceActions.length, 1);
    assert.equal(repair.clearedDeviceActions[0].deviceId, "999");
    assert.deepEqual(config.activityList.Activities[0].Roles.map((r) => String(r["DeviceId-"])), ["222"]);
    // The VolumeUp press is cleared (and the now action-less button pruned);
    // the Menu press on the surviving device is untouched.
    const volumeUp = config.mapList.ButtonMaps[0].Buttons.find((b) => b.ButtonKey === "VolumeUp");
    assert.equal(volumeUp, undefined);
    const menu = config.mapList.ButtonMaps[0].Buttons.find((b) => b.ButtonKey === "Menu");
    assert.equal(menu.ButtonAction.CommandName, "Menu");
  });

  it("Save proceeds after the repair and the revision advances", async () => {
    const posts = [];
    let savedConfig = null;
    const config = configWithMissingDevice();
    const { api, els } = loadHarness(async (path, opts) => {
      if (path === "/api/activity-save") {
        posts.push(JSON.parse(opts.body));
        return { ok: true, status: 200, text: async () => JSON.stringify({ ok: true, saved: true, revision: "rev-2" }) };
      }
      if (path === "/api/activity-config") {
        savedConfig = structuredClone(config);
        savedConfig.revision = "rev-2";
        return { ok: true, status: 200, text: async () => JSON.stringify({ ok: true, ...savedConfig }) };
      }
      if (path === "/api/activity-state") {
        return { ok: true, status: 200, text: async () => JSON.stringify({ ok: true, reply: '{"result":"-1"}' }) };
      }
      return { ok: true, status: 200, text: async () => "{}" };
    });
    api.state.config = config;
    api.state.revision = "rev-1";
    api.state.selectedId = "111";
    // The editor reconciles on load; Save reconciles again (no-op then).
    api.reconcileActivityMaps();
    api.resetIdPool();
    await api.saveActivities(false);
    assert.equal(posts.length, 1, "Save must POST /api/activity-save");
    assert.equal(posts[0].baseRevision, "rev-1");
    assert.equal(api.state.revision, "rev-2", "the saved revision is adopted");
    const savedRoles = posts[0].activityList.Activities[0].Roles;
    assert.deepEqual(savedRoles.map((r) => String(r["DeviceId-"])), ["222"]);
    assert.match(els.activityNotice.textContent, /persisted all three activity resources/);
  });

  it("a Save that cannot proceed says why in the notice and the save bar, and re-enables the buttons", async () => {
    const posts = [];
    const config = configWithMissingDevice();
    config.activityList.Activities.push({
      "Id-": 112, Name: "Watch TV", Type: 1, ActivityGroup: 1, ActivityOrder: 1,
      EnterActions: [], LeaveActions: [], Roles: []
    });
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
  });

  it("Save with nothing loaded says so instead of doing nothing", async () => {
    const { api, els } = loadHarness(async () => { throw new Error("must not fetch"); });
    api.state.config = null;
    await api.saveActivities(false);
    assert.match(els.activityNotice.textContent, /Save failed: activity resources are not loaded yet/);
    assert.match(els.activitySaveState.textContent, /Save failed: activity resources are not loaded yet/);
  });
});
