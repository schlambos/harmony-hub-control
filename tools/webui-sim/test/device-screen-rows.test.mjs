/* Device-screen rows and on-screen button icons (#310): what the web app
   reads from a device's screen, what it posts back, and that an icon chosen
   for an activity's on-screen button survives a re-save. */

import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { saveDeviceScreenRows } from "../public/js/api.js";
import {
  deviceScreenRowEdits,
  deviceScreenRowError,
  deviceScreenRows,
  touchScreenState,
} from "../public/js/views/ir-model.js";
import {
  SCREEN_ICONS,
  cleanFunctionId,
  screenIcon,
  screenIconGridMarkup,
  screenIconTile,
  searchScreenIcons,
} from "../public/js/views/screen-icons.js";
import {
  addButton,
  buildTouchControlsMapList,
  readTouchScreen,
  setIcon,
  setPressMode,
} from "../public/js/views/touch-model.js";

/* One device's screen: two rows on it, one hidden, one command on a hard key. */
function config() {
  return {
    revision: "rev1",
    activityList: { Activities: [{ "Id-": 1, Name: "Watch TV" }] },
    functionList: { FunctionMaps: [] },
    deviceList: {
      DevicesWithFeatures: [{
        Device: { "Id-": 100, Name: "Amp" },
        Commands: [{ Name: "InputTv" }, { Name: "PowerToggle" }, { Name: "DmRewind" }, { Name: "VolumeUp" }],
      }],
    },
    mapList: {
      ButtonMaps: [{
        ButtonMapIdentifier: "16417Device100",
        "ButtonMapId-": 52944094,
        Buttons: [
          { __type: "SoftRemoteButton", ButtonId: 1, TextOnRemote: "TV", MenuItem: { IndexInMenu: 0 },
            ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 100, CommandName: "InputTv", "FunctionId-": 88 } },
          { __type: "SoftRemoteButton", ButtonId: 2, TextOnRemote: "Power", MenuItem: { IndexInMenu: 1 },
            ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 100, CommandName: "PowerToggle", "FunctionId-": 116 } },
          { __type: "HardRemoteButton", ButtonId: 3, ButtonKey: "VolumeUp",
            ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 100, CommandName: "VolumeUp" } },
        ],
        MelodiousDeviceHiddenRows: { dmrewind: { hidden: true, text: "Rew", functionId: 131, index: 2 } },
      }],
    },
  };
}

describe("device-screen rows", () => {
  it("reads the rows on the screen in slot order, and the hidden ones after them", () => {
    assert.deepEqual(deviceScreenRows(config(), "100"), [
      { commandName: "InputTv", text: "TV", functionId: 88, index: 0, hidden: false },
      { commandName: "PowerToggle", text: "Power", functionId: 116, index: 1, hidden: false },
      { commandName: "DmRewind", text: "Rew", functionId: 131, index: 2, hidden: true },
    ]);
  });

  it("leaves out a hidden row whose command the device no longer has", () => {
    const c = config();
    c.deviceList.DevicesWithFeatures[0].Commands = [{ Name: "InputTv" }, { Name: "PowerToggle" }];
    assert.deepEqual(deviceScreenRows(c, "100").map((row) => row.commandName), ["InputTv", "PowerToggle"]);
  });

  it("posts every row it shows, with a place for each visible one", () => {
    const rows = deviceScreenRows(config(), "100");
    assert.deepEqual(deviceScreenRowEdits(rows), [
      { commandName: "InputTv", text: "TV", functionId: 88, hidden: false, index: 0 },
      { commandName: "PowerToggle", text: "Power", functionId: 116, hidden: false, index: 1 },
      { commandName: "DmRewind", text: "Rew", functionId: 131, hidden: true },
    ]);
    // Reordering in the editor renumbers the visible rows.
    const moved = [rows[1], rows[0], rows[2]];
    assert.deepEqual(deviceScreenRowEdits(moved).map((edit) => [edit.commandName, edit.index]),
      [["PowerToggle", 0], ["InputTv", 1], ["DmRewind", undefined]]);
  });

  it("refuses a name the hub would refuse", () => {
    const rows = deviceScreenRows(config(), "100");
    assert.equal(deviceScreenRowError(rows), null);
    assert.match(deviceScreenRowError([{ ...rows[0], text: "" }]), /needs a name/);
    assert.match(deviceScreenRowError([{ ...rows[0], text: "x".repeat(65) }]), /longer than 64/);
    assert.match(deviceScreenRowError([{ ...rows[0], text: "a\nb" }]), /can't show/);
  });

  /* A Home Assistant device's screen is "managed" (it follows the HA push),
     but the hub accepts row edits for it (#310 finding 2), so the device
     menu offers Remote screen rows whenever such a device has a screen. */
  it("a managed HA device with a screen offers its rows to the menu", () => {
    const c = config();
    c.deviceList.DevicesWithFeatures[0].Device.AutoDetectedDevice = { Id: "melodious-ha-100" };
    assert.equal(touchScreenState(c, "100"), "managed");
    assert.ok(deviceScreenRows(c, "100").length > 0);
    const view = readFileSync(new URL("../public/js/views/devices.js", import.meta.url), "utf8");
    const items = view.slice(view.indexOf("function touchScreenItems"), view.indexOf("async function openDeviceMenu"));
    assert.match(items, /screen === "managed" && deviceScreenRows\(hub\.state\.config, d\.id\)\.length/);
    assert.match(items, /id: "screen-rows", label: "Remote screen rows"/);
  });

  it("a managed HA device offers its hard keys to the menu", () => {
    const c = config();
    c.deviceList.DevicesWithFeatures[0].Device.AutoDetectedDevice = { Id: "melodious-ha-100" };
    assert.equal(touchScreenState(c, "100"), "managed");
    const view = readFileSync(new URL("../public/js/views/devices.js", import.meta.url), "utf8");
    const items = view.slice(view.indexOf("function touchScreenItems"), view.indexOf("async function openDeviceMenu"));
    const managedBlock = items.slice(items.indexOf('if (screen === "managed"'), items.indexOf('if (screen === "made")'));
    assert.match(managedBlock, /id: "screen-keys", label: "Remote screen keys"/);
    assert.match(managedBlock, /id: "screen-reset-keys", label: "Reset keys to default"/);
    const madeBlock = items.slice(items.indexOf('if (screen === "made")'));
    assert.match(madeBlock, /id: "screen-keys", label: "Remote screen keys"/);
    assert.doesNotMatch(madeBlock, /!isHaDevice\(d\)/);
  });

  it("posts the rows and detects an older hub", async (t) => {
    const posts = [];
    let reply = { ok: true, rowsEdited: true, changed: true };
    t.mock.method(globalThis, "fetch", async (path, { method, body }) => {
      posts.push([path, method, JSON.parse(body)]);
      return { ok: true, text: async () => JSON.stringify(reply) };
    });
    const rows = deviceScreenRowEdits(deviceScreenRows(config(), "100"));
    await saveDeviceScreenRows({ deviceId: 100, rows });
    assert.deepEqual(posts, [["/api/device-screen", "POST", { deviceId: "100", rows }]]);
    reply = { ok: true, changed: false };
    await assert.rejects(saveDeviceScreenRows({ deviceId: 100, rows }), /Update the hub/);
  });
});

describe("on-screen button icons", () => {
  it("lists the 98 icons the Elite draws, each with a description", () => {
    assert.equal(SCREEN_ICONS.length, 98);
    assert.equal(new Set(SCREEN_ICONS.map((icon) => icon.id)).size, 98);
    for (const icon of SCREEN_ICONS) {
      assert.ok(icon.id >= 1 && icon.id <= 270, `${icon.id} is outside the tested range`);
      assert.ok(icon.name.length > 0);
      assert.match(icon.mark, /^[\x20-\x7e]+$/);
    }
    assert.equal(screenIcon(195).mark, "HOME");
    assert.equal(screenIcon(238), null);
    assert.equal(screenIcon(999), null);
    // 215 corrected by its maker (#310): an open clapperboard behind a pair
    // of music notes, not notes with rays.
    assert.equal(screenIcon(215).name, "Clapperboard and music notes");
    assert.match(screenIconTile(215), /rotate\(-28 17 24\)/);
  });

  it("searches by id and by name", () => {
    assert.deepEqual(searchScreenIcons("195").map((icon) => icon.id), [195]);
    assert.ok(searchScreenIcons("power").length >= 3);
    assert.equal(searchScreenIcons("").length, 98);
  });

  it("previews an icon in a tile, and a FunctionId without an icon as a dash", () => {
    assert.match(screenIconTile(195), /class="screen-icon/);
    assert.match(screenIconTile(238), /class="screen-icon"/);
    assert.match(screenIconTile(238), />–</);
    // Nothing is fetched picture by picture: the hub has no folder of loose files.
    assert.doesNotMatch(screenIconGridMarkup({ current: 0 }), /<img/);
    assert.match(screenIconGridMarkup({ current: 195 }), /data-icon-pick="195" aria-pressed="true"/);
    assert.match(screenIconGridMarkup({ current: 0 }), /data-icon-pick="0" aria-pressed="true"/);
    assert.equal(cleanFunctionId("300"), 300);
    assert.equal(cleanFunctionId(999), 300);
    assert.equal(cleanFunctionId(-1), 0);
    assert.equal(cleanFunctionId("nope"), 0);
  });

  it("writes FunctionId- on a button and its long press, and keeps it across a save", () => {
    const withMap = (buttons) => ({
      revision: "rev1",
      activityList: { Activities: [{ "Id-": 1, Name: "Watch TV" }] },
      functionList: { FunctionMaps: [] },
      deviceList: { DevicesWithFeatures: [{ Device: { "Id-": 100, Name: "Amp" }, Commands: [{ Name: "PowerToggle" }] }] },
      mapList: { ButtonMaps: [{
        __type: "ActivityButtonMap",
        ButtonMapIdentifier: "16417Activity1",
        "ButtonMapId-": 52944093,
        "SurfaceId-": 1, "ButtonMapSurfaceId-": 1, "RemoteId-": 2,
        Buttons: buttons,
      }] },
    });
    const hub = withMap([]);
    let draft = readTouchScreen(hub, 1);
    draft = addButton(draft, { label: "Power", deviceId: 100, command: "PowerToggle", functionId: 116 });
    draft = setPressMode(draft, draft.rows[0].key, "oneShot");
    draft = setIcon(draft, draft.rows[0].key, 195);
    assert.equal(draft.rows[0].action.functionId, 195);
    assert.equal(draft.rows[0].longPress.functionId, 195);

    const mapList = buildTouchControlsMapList(hub, { soft: draft });
    const button = mapList.ButtonMaps[0].Buttons[0];
    assert.equal(button.ButtonAction["FunctionId-"], 195);
    assert.equal(button.ButtonLongPressAction["FunctionId-"], 195);

    // Read back what the hub would now hold: the icon is still there.
    const saved = withMap(mapList.ButtonMaps[0].Buttons);
    const again = readTouchScreen(saved, 1);
    assert.equal(again.rows[0].action.functionId, 195);
    assert.equal(again.rows[0].longPress.functionId, 195);
    // And saving it again writes the same icon.
    const rebuilt = buildTouchControlsMapList(saved, { soft: again });
    assert.equal(rebuilt.ButtonMaps[0].Buttons[0].ButtonAction["FunctionId-"], 195);
    assert.equal(rebuilt.ButtonMaps[0].Buttons[0].ButtonLongPressAction["FunctionId-"], 195);
  });

  it("leaves a separate long press's own icon alone", () => {
    const hub = {
      revision: "rev1",
      activityList: { Activities: [{ "Id-": 1, Name: "Watch TV" }] },
      functionList: { FunctionMaps: [] },
      deviceList: { DevicesWithFeatures: [{ Device: { "Id-": 100, Name: "Amp" }, Commands: [{ Name: "PowerToggle" }, { Name: "InputTv" }] }] },
      mapList: { ButtonMaps: [{
        __type: "ActivityButtonMap",
        ButtonMapIdentifier: "16417Activity1",
        "ButtonMapId-": 52944093,
        "SurfaceId-": 1, "ButtonMapSurfaceId-": 1, "RemoteId-": 2,
        Buttons: [],
      }] },
    };
    let draft = readTouchScreen(hub, 1);
    draft = addButton(draft, { label: "Power", deviceId: 100, command: "PowerToggle", functionId: 116 });
    draft = setPressMode(draft, draft.rows[0].key, "custom", { kind: "command", deviceId: 100, command: "InputTv", functionId: 88 });
    draft = setIcon(draft, draft.rows[0].key, 195);
    assert.equal(draft.rows[0].action.functionId, 195);
    assert.equal(draft.rows[0].longPress.functionId, 88);
  });
});
