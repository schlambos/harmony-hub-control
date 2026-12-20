import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  buildActivityGraph,
  draftButtonsFromMap,
  formatSwapLeftovers,
  hasActivityDeviceReferences,
  reconcileWizardButtons,
  remainingDeviceCommands,
  retargetActivitySlices,
} from "../public/js/wizard-model.js";
import { deviceUsage } from "../public/js/views/ir-model.js";
import { createModel } from "../public/js/views/advanced-editor-model.js";

const WATCH_TV_ID = 48110001;
const WATCH_MOVIE_ID = 48110002;
const LG_IR_ID = 70001001;
const LG_WEBOS_ID = 70001002;
const SHIELD_BT_ID = 70002001;
const SHIELD_ADB_ID = 70002002;

function cmd(name, fnId, transportType = 1) {
  return { Name: name, "FunctionId-": fnId, TransportType: transportType };
}

function action(deviceId, commandName, fnId, eventType = 1) {
  return {
    "DeviceId-": deviceId,
    __type: "ButtonCommandAction",
    "FunctionId-": fnId,
    Id: 0,
    CommandName: commandName,
    EventType: eventType,
    Order: 0,
  };
}

function hardBtn(id, key, press, longPress = null, doublePress = null) {
  return {
    ButtonId: id,
    ButtonState: 1,
    __type: "HardRemoteButton",
    FunctionGroupType: 0,
    ButtonKey: key,
    ButtonAction: press,
    ButtonLongPressAction: longPress,
    ButtonDoublePressAction: doublePress,
  };
}

function softBtn(id, label, index, press) {
  return {
    ButtonId: id,
    ButtonState: 1,
    __type: "SoftRemoteButton",
    FunctionGroupType: 1,
    TextOnRemote: label,
    MenuItem: { IndexInMenu: index, MenuName: `Activity.${WATCH_TV_ID}` },
    ButtonAction: press,
    ButtonLongPressAction: null,
    ButtonDoublePressAction: null,
  };
}

function migratedConfig({ includeUnmatched = true } = {}) {
  const lgIrCommands = [
    cmd("VolumeUp", 101, 1),
    cmd("VolumeDown", 102, 1),
    cmd("Mute", 103, 1),
    cmd("Info", 104, 1),
    cmd("Aspect", 105, 1),
    cmd("EnergySaving", 106, 1),
    cmd("PictureMode", 107, 1),
  ];
  const lgWebOsCommands = [
    cmd("VolumeUp", 201, 64),
    cmd("VolumeDown", 202, 64),
    cmd("Mute", 203, 64),
    cmd("Info", 204, 64),
    cmd("Aspect", 205, 64),
  ];
  const shieldBtCommands = [
    cmd("DirectionUp", 301, 32),
    cmd("DirectionDown", 302, 32),
    cmd("Select", 303, 32),
    cmd("Back", 304, 32),
    cmd("Home", 305, 32),
    cmd("Play", 306, 32),
    cmd("Pause", 307, 32),
    cmd("BtSleep", 308, 32),
  ];
  const shieldAdbCommands = [
    cmd("DirectionUp", 401, 64),
    cmd("DirectionDown", 402, 64),
    cmd("Select", 403, 64),
    cmd("Back", 404, 64),
    cmd("Home", 405, 64),
    cmd("Play", 406, 64),
    cmd("Pause", 407, 64),
  ];

  const watchTv16414Buttons = [
    hardBtn(9001, "VolumeUp", action(LG_IR_ID, "VolumeUp", 101, 1), action(LG_IR_ID, "Mute", 103, 2), action(LG_IR_ID, "Info", 104, 3)),
    hardBtn(9002, "VolumeDown", action(LG_IR_ID, "VolumeDown", 102, 1)),
    hardBtn(9003, "DirectionUp", action(SHIELD_BT_ID, "DirectionUp", 301, 1), action(SHIELD_BT_ID, "Home", 305, 2)),
    hardBtn(9004, "Select", action(SHIELD_BT_ID, "Select", 303, 1), null, action(SHIELD_BT_ID, "Back", 304, 3)),
    hardBtn(9005, "Play", action(SHIELD_BT_ID, "Play", 306, 1)),
  ];
  if (includeUnmatched) {
    watchTv16414Buttons.push(
      hardBtn(9006, "Guide", action(LG_IR_ID, "EnergySaving", 106, 1)),
      hardBtn(9007, "Sleep", action(SHIELD_BT_ID, "BtSleep", 308, 1)),
    );
  }

  const watchTv16417Buttons = [
    ...watchTv16414Buttons.map((b, i) => ({ ...structuredClone(b), ButtonId: 9101 + i })),
    softBtn(9120, "Aspect", 0, action(LG_IR_ID, "Aspect", 105, 1)),
  ];
  const watchTvSequences = [
    {
      SequenceId: 8001,
      Name: "Night Mode",
      Actions: [
        { ...action(LG_IR_ID, "Mute", 103, 0), Order: 0 },
        { ...action(SHIELD_BT_ID, "Pause", 307, 0), Order: 1 },
        ...(includeUnmatched ? [{ ...action(LG_IR_ID, "PictureMode", 107, 0), Order: 2 }] : []),
      ],
    },
  ];

  return {
    ok: true,
    revision: "rev-1",
    deviceList: {
      DevicesWithFeatures: [
        { Device: { "Id-": LG_IR_ID, Name: "LG TV (IR)", Transport: 1 }, Commands: lgIrCommands },
        { Device: { "Id-": LG_WEBOS_ID, Name: "LG TV (WebOS)", Transport: 64, AutoDetectedDevice: { Id: "melodious-webos-1" } }, Commands: lgWebOsCommands },
        { Device: { "Id-": SHIELD_BT_ID, Name: "Nvidia Shield (BT)", Transport: 32 }, Commands: shieldBtCommands },
        { Device: { "Id-": SHIELD_ADB_ID, Name: "Nvidia Shield (ADB)", Transport: 64, AutoDetectedDevice: { Id: "melodious-androidtv-1" } }, Commands: shieldAdbCommands },
      ],
    },
    activityList: {
      Activities: [
        {
          "Id-": WATCH_TV_ID,
          Name: "Watch Shield",
          ActivityDisplayName: "Watch Shield",
          Type: 1,
          ActivityGroup: 1,
          ActivityOrder: 0,
          Roles: [
            { "Id-": 1001, __type: "DisplayActivityRole", "DeviceId-": LG_IR_ID, SelectedInput: { "Id-": 1, Name: "HDMI1", ChannelNumber: null }, PowerOnOrder: 1, PowerOffOrder: 2 },
            { "Id-": 1002, __type: "VolumeActivityRole", "DeviceId-": LG_IR_ID, SelectedInput: null, PowerOnOrder: 1, PowerOffOrder: 2 },
            { "Id-": 1003, __type: "PlayMediaActivityRole", "DeviceId-": SHIELD_BT_ID, SelectedInput: null, PowerOnOrder: 2, PowerOffOrder: 1 },
          ],
          EnterActions: [],
          LeaveActions: [],
        },
        {
          "Id-": WATCH_MOVIE_ID,
          Name: "Watch Movie",
          ActivityDisplayName: "Watch Movie",
          Type: 1,
          ActivityGroup: 1,
          ActivityOrder: 1,
          Roles: [
            { "Id-": 2001, __type: "DisplayActivityRole", "DeviceId-": LG_IR_ID, SelectedInput: null, PowerOnOrder: 1, PowerOffOrder: 1 },
          ],
          EnterActions: [],
          LeaveActions: [],
        },
      ],
    },
    mapList: {
      ButtonMaps: [
        {
          __type: "ActivityButtonMap",
          ButtonMapIdentifier: `16414Activity${WATCH_TV_ID}`,
          "ActivityId-": WATCH_TV_ID,
          "ButtonMapId-": 60001,
          "RemoteId-": 1,
          "SurfaceId-": 1,
          "ButtonMapSurfaceId-": 1,
          Buttons: watchTv16414Buttons,
          Sequences: structuredClone(watchTvSequences),
        },
        {
          __type: "ActivityButtonMap",
          ButtonMapIdentifier: `16417Activity${WATCH_TV_ID}`,
          "ActivityId-": WATCH_TV_ID,
          "ButtonMapId-": 60002,
          "RemoteId-": 2,
          "SurfaceId-": 2,
          "ButtonMapSurfaceId-": 2,
          Buttons: watchTv16417Buttons,
          Sequences: structuredClone(watchTvSequences),
        },
        {
          __type: "ActivityButtonMap",
          ButtonMapIdentifier: `16414Activity${WATCH_MOVIE_ID}`,
          "ActivityId-": WATCH_MOVIE_ID,
          "ButtonMapId-": 60003,
          "RemoteId-": 1,
          "SurfaceId-": 1,
          "ButtonMapSurfaceId-": 1,
          Buttons: [hardBtn(9201, "VolumeUp", action(LG_IR_ID, "VolumeUp", 101, 1))],
          Sequences: [],
        },
      ],
    },
    functionList: {
      FunctionMaps: [
        {
          __type: "ActivityFunctionMap",
          "ActivityId-": WATCH_TV_ID,
          UIModeName: `Functions.UserConfigurator.${WATCH_TV_ID}`,
          FunctionGroups: [
            {
              Name: "Volume",
              Functions: [
                { "DeviceId-": LG_IR_ID, __type: "FunctionAction", Name: "VolumeUp", CommandName: "VolumeUp", "FunctionId-": 101 },
                { "DeviceId-": LG_IR_ID, __type: "FunctionAction", Name: "VolumeDown", CommandName: "VolumeDown", "FunctionId-": 102 },
              ],
            },
            {
              Name: "NavigationBasic",
              Functions: [
                { "DeviceId-": SHIELD_BT_ID, __type: "FunctionAction", Name: "DirectionUp", CommandName: "DirectionUp", "FunctionId-": 301 },
                { "DeviceId-": SHIELD_BT_ID, __type: "FunctionAction", Name: "Select", CommandName: "Select", "FunctionId-": 303 },
              ],
            },
          ],
        },
        {
          __type: "ActivityFunctionMap",
          "ActivityId-": WATCH_MOVIE_ID,
          UIModeName: `Functions.UserConfigurator.${WATCH_MOVIE_ID}`,
          FunctionGroups: [
            {
              Name: "Volume",
              Functions: [
                { "DeviceId-": LG_IR_ID, __type: "FunctionAction", Name: "VolumeUp", CommandName: "VolumeUp", "FunctionId-": 101 },
              ],
            },
          ],
        },
      ],
    },
  };
}

function wizardDraft(config, activityId) {
  const act = config.activityList.Activities.find((a) => a["Id-"] === activityId);
  const map = config.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${activityId}`);
  const roles = act.Roles.map((r) => ({
    deviceId: String(r["DeviceId-"]),
    roleType: r.__type,
    input: r.SelectedInput?.Name ?? "",
    powerDelay: "",
  }));
  const devices = config.deviceList.DevicesWithFeatures.map((e) => ({
    id: String(e.Device["Id-"]),
    name: e.Device.Name,
    commands: e.Commands.map((c) => ({ name: c.Name, functionId: c["FunctionId-"] })),
  }));
  const buttons = reconcileWizardButtons(draftButtonsFromMap(map), roles, devices, { fillDefaults: false });
  return { name: act.Name, type: act.Type, roles, buttons, deviceSwaps: [] };
}

describe("device swap retargeting (issue #714)", () => {
  it("uses the swap result as the editor report and omits commands removed before save", () => {
    const map = migratedConfig().mapList.ButtonMaps[0];
    const report = retargetActivitySlices({
      maps: [map], fromId: LG_IR_ID, fromName: "IR TV", toName: "WebOS TV",
      toDevice: { Device: { "Id-": LG_WEBOS_ID }, Commands: [cmd("VOLUMEUP", 201), cmd("VolumeUp", 202)] },
    });
    assert.equal(map.Buttons[0].ButtonAction["FunctionId-"], 201);
    map.Sequences = [];
    const text = formatSwapLeftovers("Watch", [report], { maps: [map] });
    assert.match(text, /IR TV/);
    assert.match(text, /WebOS TV/);
    assert.match(text, /EnergySaving/);
    assert.doesNotMatch(text, /PictureMode|VolumeUp/i);
  });

  it("moves press, long-press, double-press, soft buttons, sequences, and control groups on IR TV -> WebOS TV swap and reports unmatched leftovers", () => {
    const config = migratedConfig({ includeUnmatched: true });
    const draft = wizardDraft(config, WATCH_TV_ID);
    const otherMapBefore = structuredClone(config.mapList.ButtonMaps.find((m) => m["ActivityId-"] === WATCH_MOVIE_ID));
    const otherFnBefore = structuredClone(config.functionList.FunctionMaps.find((m) => m["ActivityId-"] === WATCH_MOVIE_ID));

    // Swap LG TV (IR) -> LG TV (WebOS) in both Display and Volume roles.
    for (const r of draft.roles) {
      if (r.deviceId === String(LG_IR_ID)) r.deviceId = String(LG_WEBOS_ID);
    }
    draft.deviceSwaps = [{ fromId: String(LG_IR_ID), toId: String(LG_WEBOS_ID) }];

    const graph = buildActivityGraph({ config, draft, editId: String(WATCH_TV_ID) });
    const m16414 = graph.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${WATCH_TV_ID}`);
    const m16417 = graph.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${WATCH_TV_ID}`);
    const fn = graph.functionList.FunctionMaps.find((m) => m["ActivityId-"] === WATCH_TV_ID);

    // 16414 press, long-press, double-press retargeted with WebOS FunctionIds
    const volUp = m16414.Buttons.find((b) => b.ButtonKey === "VolumeUp");
    assert.equal(volUp.ButtonAction["DeviceId-"], LG_WEBOS_ID);
    assert.equal(volUp.ButtonAction["FunctionId-"], 201);
    assert.equal(volUp.ButtonLongPressAction["DeviceId-"], LG_WEBOS_ID);
    assert.equal(volUp.ButtonLongPressAction["FunctionId-"], 203);
    assert.equal(volUp.ButtonDoublePressAction["DeviceId-"], LG_WEBOS_ID);
    assert.equal(volUp.ButtonDoublePressAction["FunctionId-"], 204);

    // 16417 Touch soft button retargeted too
    const aspect = m16417.Buttons.find((b) => b.TextOnRemote === "Aspect");
    assert.equal(aspect.ButtonAction["DeviceId-"], LG_WEBOS_ID);
    assert.equal(aspect.ButtonAction["FunctionId-"], 205);

    // Sequence step for Mute moved; unmatched PictureMode stayed on IR TV
    const seq14 = m16414.Sequences[0];
    assert.equal(seq14.Actions[0]["DeviceId-"], LG_WEBOS_ID);
    assert.equal(seq14.Actions[0]["FunctionId-"], 203);
    assert.equal(seq14.Actions[2]["DeviceId-"], LG_IR_ID);
    assert.equal(seq14.Actions[2].CommandName, "PictureMode");

    // Control-group functions moved
    const volGroup = fn.FunctionGroups.find((g) => g.Name === "Volume");
    assert.deepEqual(volGroup.Functions.map((f) => [f["DeviceId-"], f["FunctionId-"]]), [
      [LG_WEBOS_ID, 201],
      [LG_WEBOS_ID, 202],
    ]);

    // Unmatched button stayed on IR TV and is reported by name
    const guide = m16414.Buttons.find((b) => b.ButtonKey === "Guide");
    assert.equal(guide.ButtonAction["DeviceId-"], LG_IR_ID);
    assert.equal(guide.ButtonAction.CommandName, "EnergySaving");
    assert.equal(graph.retargetReports.length, 1);
    assert.deepEqual(graph.retargetReports[0].unmatched.sort(), ["EnergySaving", "PictureMode"]);
    const msg = formatSwapLeftovers(graph.name, graph.retargetReports);
    assert.match(msg, /EnergySaving/);
    assert.match(msg, /PictureMode/);
    assert.match(msg, /LG TV \(WebOS\)/);
    assert.match(msg, /LG TV \(IR\)/);

    // Other activity using LG TV (IR) is untouched
    const otherMapAfter = graph.mapList.ButtonMaps.find((m) => m["ActivityId-"] === WATCH_MOVIE_ID);
    const otherFnAfter = graph.functionList.FunctionMaps.find((m) => m["ActivityId-"] === WATCH_MOVIE_ID);
    assert.deepEqual(otherMapAfter, otherMapBefore);
    assert.deepEqual(otherFnAfter, otherFnBefore);

    // Delete guard on IR TV: in Watch Shield, blocked ONLY by the leftover button (not Volume/Aspect)
    const savedConfig = { ...config, activityList: graph.activityList, mapList: graph.mapList, functionList: graph.functionList };
    const usage = deviceUsage(savedConfig, LG_IR_ID);
    assert.ok(usage.uses.includes('a button in activity "Watch Shield"'));
    assert.ok(!usage.uses.some((u) => u.includes("Watch Shield") && u.includes("role")));
  });

  it("unblocks deleting the old device completely when every command exists on the new device", () => {
    const config = migratedConfig({ includeUnmatched: false });
    // Remove Watch Movie so Watch Shield is the only activity using LG TV (IR).
    config.activityList.Activities = config.activityList.Activities.filter((a) => a["Id-"] === WATCH_TV_ID);
    config.mapList.ButtonMaps = config.mapList.ButtonMaps.filter((m) => m["ActivityId-"] === WATCH_TV_ID);
    config.functionList.FunctionMaps = config.functionList.FunctionMaps.filter((m) => m["ActivityId-"] === WATCH_TV_ID);

    const draft = wizardDraft(config, WATCH_TV_ID);
    for (const r of draft.roles) {
      if (r.deviceId === String(LG_IR_ID)) r.deviceId = String(LG_WEBOS_ID);
    }
    draft.deviceSwaps = [{ fromId: String(LG_IR_ID), toId: String(LG_WEBOS_ID) }];

    const graph = buildActivityGraph({ config, draft, editId: String(WATCH_TV_ID) });
    assert.deepEqual(graph.retargetReports[0].unmatched, []);
    assert.equal(formatSwapLeftovers(graph.name, graph.retargetReports), "");

    const savedConfig = { ...config, activityList: graph.activityList, mapList: graph.mapList, functionList: graph.functionList };
    const usage = deviceUsage(savedConfig, LG_IR_ID);
    assert.deepEqual(usage.uses, []);
    assert.deepEqual(usage.cleanable, []);
  });

  it("moves Bluetooth Shield -> ADB Shield mappings and reports unmatched commands", () => {
    const config = migratedConfig({ includeUnmatched: true });
    const draft = wizardDraft(config, WATCH_TV_ID);
    for (const r of draft.roles) {
      if (r.deviceId === String(SHIELD_BT_ID)) r.deviceId = String(SHIELD_ADB_ID);
    }
    draft.deviceSwaps = [{ fromId: String(SHIELD_BT_ID), toId: String(SHIELD_ADB_ID) }];

    const graph = buildActivityGraph({ config, draft, editId: String(WATCH_TV_ID) });
    const m16414 = graph.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${WATCH_TV_ID}`);
    const fn = graph.functionList.FunctionMaps.find((m) => m["ActivityId-"] === WATCH_TV_ID);

    const up = m16414.Buttons.find((b) => b.ButtonKey === "DirectionUp");
    assert.equal(up.ButtonAction["DeviceId-"], SHIELD_ADB_ID);
    assert.equal(up.ButtonAction["FunctionId-"], 401);
    assert.equal(up.ButtonLongPressAction["DeviceId-"], SHIELD_ADB_ID);
    assert.equal(up.ButtonLongPressAction["FunctionId-"], 405);

    const sel = m16414.Buttons.find((b) => b.ButtonKey === "Select");
    assert.equal(sel.ButtonAction["DeviceId-"], SHIELD_ADB_ID);
    assert.equal(sel.ButtonDoublePressAction["DeviceId-"], SHIELD_ADB_ID);
    assert.equal(sel.ButtonDoublePressAction["FunctionId-"], 404);

    // Sequence step for Pause moved to ADB Shield
    assert.equal(m16414.Sequences[0].Actions[1]["DeviceId-"], SHIELD_ADB_ID);
    assert.equal(m16414.Sequences[0].Actions[1]["FunctionId-"], 407);

    // Control group moved to ADB Shield
    const navGroup = fn.FunctionGroups.find((g) => g.Name === "NavigationBasic");
    assert.deepEqual(navGroup.Functions.map((f) => f["DeviceId-"]), [SHIELD_ADB_ID, SHIELD_ADB_ID]);

    // Unmatched BtSleep stayed on BT Shield and is reported
    const sleep = m16414.Buttons.find((b) => b.ButtonKey === "Sleep");
    assert.equal(sleep.ButtonAction["DeviceId-"], SHIELD_BT_ID);
    assert.deepEqual(graph.retargetReports[0].unmatched, ["BtSleep"]);
  });

  it("changes nothing in buttons, sequences, or control groups when the offer is declined", () => {
    const config = migratedConfig({ includeUnmatched: true });
    const draft = wizardDraft(config, WATCH_TV_ID);
    for (const r of draft.roles) {
      if (r.deviceId === String(LG_IR_ID)) r.deviceId = String(LG_WEBOS_ID);
    }
    // Offer declined -> no deviceSwaps entry
    draft.deviceSwaps = [];

    const graph = buildActivityGraph({ config, draft, editId: String(WATCH_TV_ID) });
    const m16414 = graph.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${WATCH_TV_ID}`);
    const m16417 = graph.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${WATCH_TV_ID}`);
    const fn = graph.functionList.FunctionMaps.find((m) => m["ActivityId-"] === WATCH_TV_ID);

    assert.equal(m16414.Buttons.find((b) => b.ButtonKey === "VolumeUp").ButtonAction["DeviceId-"], LG_IR_ID);
    assert.equal(m16417.Buttons.find((b) => b.TextOnRemote === "Aspect").ButtonAction["DeviceId-"], LG_IR_ID);
    assert.equal(m16414.Sequences[0].Actions[0]["DeviceId-"], LG_IR_ID);
    assert.equal(fn.FunctionGroups.find((g) => g.Name === "Volume").Functions[0]["DeviceId-"], LG_IR_ID);
    assert.deepEqual(graph.retargetReports, []);
  });

  it("omits a manually cleared unmatched button from the post-save leftover report", () => {
    const config = migratedConfig({ includeUnmatched: true });
    const draft = wizardDraft(config, WATCH_TV_ID);
    // User clears Guide on step 3 before saving (mirrored off 16417 on save)
    delete draft.buttons.Guide;
    for (const r of draft.roles) {
      if (r.deviceId === String(LG_IR_ID)) r.deviceId = String(LG_WEBOS_ID);
    }
    draft.deviceSwaps = [{ fromId: String(LG_IR_ID), toId: String(LG_WEBOS_ID) }];

    const graph = buildActivityGraph({ config, draft, editId: String(WATCH_TV_ID) });
    // EnergySaving was cleared on 16414 and mirrored off 16417, so only PictureMode (in sequence) remains
    assert.deepEqual(graph.retargetReports[0].unmatched, ["PictureMode"]);
  });

  it("advanced editor swap retargets maps and control groups in one save and leaves other activities untouched", async () => {
    let current = migratedConfig({ includeUnmatched: true });
    let posted = null;
    const model = createModel({
      hub: {
        config: () => current,
        refresh: async () => current,
        reload: async () => current,
      },
      api: {
        saveActivity: async (body) => {
          posted = body;
          current = { ...current, revision: "rev-2", ...body };
          return { ok: true, revision: "rev-2" };
        },
      },
    });

    assert.equal(model.open(WATCH_TV_ID), true);
    assert.equal(hasActivityDeviceReferences({ maps: model.draft.maps, fn: model.draft.fn }, SHIELD_BT_ID), true);

    const adbEntry = current.deviceList.DevicesWithFeatures.find((e) => e.Device["Id-"] === SHIELD_ADB_ID);
    let retargetRes;
    model.apply((d) => {
      const role = d.activity.Roles.find((r) => r["DeviceId-"] === SHIELD_BT_ID);
      role["DeviceId-"] = SHIELD_ADB_ID;
      role.SelectedInput = null;
      retargetRes = retargetActivitySlices({ maps: d.maps, fn: d.fn, fromId: SHIELD_BT_ID, toDevice: adbEntry });
    });

    assert.ok(retargetRes.moved > 0);
    assert.deepEqual(retargetRes.unmatched, ["BtSleep"]);

    const saved = await model.save();
    assert.equal(saved.kind, "saved");
    assert.ok(posted.activityList && posted.mapList && posted.functionList, "role, maps, and control groups saved together");

    const still = remainingDeviceCommands({ maps: model.draft.maps, fn: model.draft.fn }, SHIELD_BT_ID);
    assert.deepEqual([...still], ["BtSleep"]);

    // Other activity untouched
    const movieMap = posted.mapList.ButtonMaps.find((m) => m["ActivityId-"] === WATCH_MOVIE_ID);
    assert.equal(movieMap.Buttons[0].ButtonAction["DeviceId-"], LG_IR_ID);
  });
});
