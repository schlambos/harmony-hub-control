import { describe, it, beforeEach, afterEach } from "node:test";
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

/* -- DOM harness (copied from sprint5-hold-and-numpad.test.mjs) so the real
   wizard view runs in Node ---------------------------------------------- */

const decodeEntities = (s) => String(s ?? "")
  .replace(/&quot;/g, '"').replace(/&apos;/g, "'").replace(/&#39;/g, "'")
  .replace(/&lt;/g, "<").replace(/&gt;/g, ">").replace(/&amp;/g, "&");

const VOID_TAGS = new Set(["area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"]);

function selectorMatch(node, sel) {
  if (!node || node.nodeType !== 1) return false;
  // Support chained simple selectors like `[data-button="0"] [data-press="Hold"]`
  const parts = sel.trim().split(/\s+/);
  if (parts.length > 1) {
    if (!selectorMatch(node, parts[parts.length - 1])) return false;
    let cur = node.parentNode;
    let pi = parts.length - 2;
    while (cur && pi >= 0) {
      if (selectorMatch(cur, parts[pi])) pi -= 1;
      cur = cur.parentNode;
    }
    return pi < 0;
  }
  let rest = parts[0];
  const tag = rest.match(/^([a-zA-Z0-9_-]+)/)?.[1];
  if (tag) {
    if (node.tagName !== tag.toUpperCase()) return false;
    rest = rest.slice(tag.length);
  }
  while (rest.length) {
    if (rest.startsWith("#")) {
      const m = rest.match(/^#([a-zA-Z0-9_-]+)/);
      if (!m || node.id !== m[1]) return false;
      rest = rest.slice(m[0].length);
    } else if (rest.startsWith(".")) {
      const m = rest.match(/^\.([a-zA-Z0-9_-]+)/);
      if (!m || !node.classList.contains(m[1])) return false;
      rest = rest.slice(m[0].length);
    } else if (rest.startsWith("[")) {
      const m = rest.match(/^\[([^=\]]+)(?:="([^"]*)")?\]/);
      if (!m) return false;
      const val = node.getAttribute(m[1]);
      if (m[2] !== undefined ? val !== m[2] : val === null) return false;
      rest = rest.slice(m[0].length);
    } else if (rest.startsWith(":disabled")) {
      if (!node.disabled) return false;
      rest = rest.slice(9);
    } else if (rest.startsWith(":not(:disabled)")) {
      if (node.disabled) return false;
      rest = rest.slice(15);
    } else if (rest.startsWith(":last-of-type")) {
      const siblings = (node.parentNode?.children ?? []).filter((c) => c.tagName === node.tagName);
      if (siblings[siblings.length - 1] !== node) return false;
      rest = rest.slice(13);
    } else {
      return false;
    }
  }
  return true;
}

class DomClassList {
  constructor(el) { this.el = el; }
  _set() { return new Set(String(this.el.attributes.get("class") ?? "").split(/\s+/).filter(Boolean)); }
  _save(s) { this.el.setAttribute("class", [...s].join(" ")); }
  add(...n) { const s = this._set(); for (const x of n) for (const p of String(x).split(/\s+/)) if (p) s.add(p); this._save(s); }
  remove(...n) { const s = this._set(); for (const x of n) s.delete(x); this._save(s); }
  toggle(x, force) { const s = this._set(); const on = force !== undefined ? Boolean(force) : !s.has(x); if (on) s.add(x); else s.delete(x); this._save(s); return on; }
  contains(x) { return this._set().has(x); }
  toString() { return this.el.attributes.get("class") ?? ""; }
}

class DomElement {
  constructor(tag, doc) {
    this.nodeType = 1;
    this.ownerDocument = doc;
    this.tagName = String(tag).toUpperCase();
    this.children = [];
    this.attributes = Object.assign(new Map(), {
      [Symbol.iterator]: () => [...this.attributes.entries()].map(([name, value]) => ({ name, value }))[Symbol.iterator](),
    });
    this.dataset = {};
    this.listeners = new Map();
    this.classList = new DomClassList(this);
    this.style = {};
    this.parentNode = null;
    this.hidden = false;
    this.open = false;
    this.disabled = false;
    this.checked = false;
    this._value = undefined;
    this._text = "";
    this.scrollTop = 0;
    this.scrollLeft = 0;
    this.clientHeight = 400;
    this.clientWidth = 400;
    this.offsetLeft = 0;
    this.offsetTop = 0;
    this.offsetHeight = 40;
    this.offsetWidth = 80;
  }
  get id() { return this.attributes.get("id") ?? ""; }
  set id(v) { this.setAttribute("id", v); }
  get className() { return this.attributes.get("class") ?? ""; }
  set className(v) { this.setAttribute("class", v); }
  get value() {
    if (this._value !== undefined) return this._value;
    if (this.tagName === "SELECT") {
      const opt = this.querySelectorAll("option").find((o) => o.attributes.has("selected")) ?? this.querySelector("option");
      return opt ? (opt.getAttribute("value") ?? opt.textContent) : "";
    }
    return this.getAttribute("value") ?? "";
  }
  set value(v) {
    this._value = String(v ?? "");
    this.setAttribute("value", this._value);
  }
  setAttribute(k, v) {
    const val = String(v);
    this.attributes.set(k, val);
    if (k.startsWith("data-")) {
      const key = k.slice(5).replace(/-([a-z])/g, (_, ch) => ch.toUpperCase());
      this.dataset[key] = val;
    }
    if (k === "disabled") this.disabled = true;
    if (k === "checked") this.checked = true;
    if (k === "hidden") this.hidden = true;
  }
  getAttribute(k) { return this.attributes.get(k) ?? null; }
  hasAttribute(k) { return this.attributes.has(k); }
  removeAttribute(k) {
    this.attributes.delete(k);
    if (k === "disabled") this.disabled = false;
    if (k === "checked") this.checked = false;
    if (k === "hidden") this.hidden = false;
  }
  get isConnected() {
    let cur = this;
    while (cur.parentNode) cur = cur.parentNode;
    return cur === this.ownerDocument?.documentElement || cur === this.ownerDocument?.body;
  }
  appendChild(child) {
    if (child && typeof child === "object") {
      child.parentNode = this;
      this.children.push(child);
    }
    return child;
  }
  replaceChildren(...nodes) {
    this.children = [];
    this._text = "";
    for (const n of nodes) this.appendChild(n);
  }
  remove() {
    if (!this.parentNode) return;
    const i = this.parentNode.children.indexOf(this);
    if (i >= 0) this.parentNode.children.splice(i, 1);
    this.parentNode = null;
  }
  set textContent(v) { this.children = []; this._text = String(v ?? ""); }
  get textContent() {
    if (this.children.length) return this.children.map((c) => c.textContent).join("");
    return this._text;
  }
  set innerHTML(html) {
    this.children = [];
    this._text = "";
    parseHtmlInto(this, String(html ?? ""));
  }
  get innerHTML() {
    return this.children.map((c) => c._serialize()).join("") || this._text;
  }
  _serialize() {
    if (this.nodeType === 3) return this._text;
    const attrs = [...this.attributes.entries()].map(([k, v]) => ` ${k}="${v}"`).join("");
    return `<${this.tagName.toLowerCase()}${attrs}>${this.innerHTML}</${this.tagName.toLowerCase()}>`;
  }
  addEventListener(ev, fn) {
    if (!this.listeners.has(ev)) this.listeners.set(ev, []);
    this.listeners.get(ev).push(fn);
  }
  removeEventListener(ev, fn) {
    const list = this.listeners.get(ev);
    if (list) this.listeners.set(ev, list.filter((f) => f !== fn));
  }
  dispatchEvent(event) {
    event.target ??= this;
    event.preventDefault ??= () => {};
    event.stopPropagation ??= () => { event._stopped = true; };
    let cur = this;
    while (cur) {
      event.currentTarget = cur;
      for (const fn of cur.listeners.get(event.type) ?? []) fn(event);
      if (event._stopped) break;
      cur = cur.parentNode;
    }
  }
  click() {
    if (this.disabled) return;
    this.dispatchEvent({ type: "click", target: this });
  }
  changeValue(val) {
    this.value = val;
    this.dispatchEvent({ type: "change", target: this });
  }
  inputValue(val) {
    this.value = val;
    this.dispatchEvent({ type: "input", target: this });
  }
  showModal() { this.open = true; }
  scrollIntoView() {}
  close() {
    this.open = false;
    for (const fn of this.listeners.get("close") ?? []) fn({ type: "close", target: this });
  }
  focus() { this.ownerDocument.activeElement = this; }
  closest(sel) {
    let cur = this;
    while (cur && cur.nodeType === 1) {
      if (sel.split(",").some((s) => selectorMatch(cur, s))) return cur;
      cur = cur.parentNode;
    }
    return null;
  }
  matches(sel) { return sel.split(",").some((s) => selectorMatch(this, s)); }
  querySelectorAll(sel) {
    const out = [];
    const sels = sel.split(",").map((s) => s.trim());
    const walk = (n) => {
      for (const c of n.children) {
        if (c.nodeType === 1) {
          if (sels.some((s) => selectorMatch(c, s))) out.push(c);
          walk(c);
        }
      }
    };
    walk(this);
    return out;
  }
  querySelector(sel) { return this.querySelectorAll(sel)[0] ?? null; }
  contains(node) {
    let cur = node;
    while (cur) { if (cur === this) return true; cur = cur.parentNode; }
    return false;
  }
}

function parseHtmlInto(parent, html) {
  const stack = [parent];
  const tokenRe = /<!--[\s\S]*?-->|<(\/?)([a-zA-Z0-9_-]+)([^>]*)>|([^<]+)/g;
  let m;
  while ((m = tokenRe.exec(html))) {
    if (m[4] !== undefined) {
      const txt = decodeEntities(m[4]);
      if (txt) {
        const textNode = { nodeType: 3, parentNode: stack[stack.length - 1], _text: txt, get textContent() { return this._text; }, _serialize() { return this._text; }, children: [] };
        stack[stack.length - 1].children.push(textNode);
      }
      continue;
    }
    if (!m[2]) continue;
    const closing = m[1] === "/";
    const tag = m[2].toLowerCase();
    if (closing) {
      for (let i = stack.length - 1; i > 0; i--) {
        if (stack[i].tagName === tag.toUpperCase()) { stack.length = i; break; }
      }
      continue;
    }
    const el = new DomElement(tag, parent.ownerDocument);
    const attrRe = /([a-zA-Z0-9_:-]+)(?:=(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?/g;
    let am;
    const rawAttrs = m[3];
    while ((am = attrRe.exec(rawAttrs))) {
      el.setAttribute(am[1], decodeEntities(am[2] ?? am[3] ?? am[4] ?? ""));
    }
    stack[stack.length - 1].appendChild(el);
    if (!VOID_TAGS.has(tag) && !rawAttrs.trimEnd().endsWith("/")) stack.push(el);
  }
}

function installDom() {
  const doc = {
    activeElement: null,
    listeners: new Map(),
    createElement: (tag) => new DomElement(tag, doc),
    addEventListener(ev, fn) { if (!this.listeners.has(ev)) this.listeners.set(ev, []); this.listeners.get(ev).push(fn); },
    dispatchEvent(event) { for (const fn of this.listeners.get(event.type) ?? []) fn(event); },
    getElementById(id) { return this.body.querySelector(`#${id}`); },
    querySelector(s) { return this.body.querySelector(s); },
    querySelectorAll(s) { return this.body.querySelectorAll(s); },
  };
  doc.documentElement = new DomElement("html", doc);
  doc.body = new DomElement("body", doc);
  doc.documentElement.appendChild(doc.body);
  doc.body.innerHTML = `<div id="appBar"></div><div id="snackbars"></div><main id="main"></main>`;

  const saved = {
    document: globalThis.document,
    window: globalThis.window,
    location: globalThis.location,
    CSS: globalThis.CSS,
    fetch: globalThis.fetch,
    CustomEvent: globalThis.CustomEvent,
    localStorage: globalThis.localStorage,
    matchMedia: globalThis.matchMedia,
  };
  globalThis.document = doc;
  globalThis.CSS = { escape: (s) => String(s).replace(/["\\]/g, "\\$&") };
  globalThis.CustomEvent = class CustomEvent { constructor(t, o = {}) { this.type = t; this.detail = o.detail; } };
  globalThis.localStorage = { getItem: () => null, setItem() {} };
  globalThis.matchMedia = () => ({ matches: false });
  globalThis.location = { hash: "#activities" };
  globalThis.window = {
    location: globalThis.location,
    addEventListener() {},
    removeEventListener() {},
    scrollTo() {},
  };
  return {
    doc,
    restore() {
      for (const [k, v] of Object.entries(saved)) {
        if (v === undefined) delete globalThis[k];
        else globalThis[k] = v;
      }
    },
  };
}

function makeConfig() {
  return {
    ok: true,
    revision: "rev1",
    activityList: {
      Activities: [{
        "Id-": 100, Name: "Watch TV", ActivityDisplayName: "Watch TV", ActivityOrder: 0, Type: 1, ActivityGroup: 1,
        IsTuningDefault: true, EnterActions: [], LeaveActions: [],
        Roles: [
          { __type: "DisplayActivityRole", "DeviceId-": 10, "Id-": 9001, PowerOnOrder: 0, PowerOffOrder: 0, SelectedInput: null, NextDevicePowerOnDelay: null },
          { __type: "ChannelChangingActivityRole", "DeviceId-": 10, "Id-": 9002, PowerOnOrder: 0, PowerOffOrder: 0, SelectedInput: null, NextDevicePowerOnDelay: null },
        ],
      }],
    },
    mapList: {
      ButtonMaps: [
        {
          __type: "ActivityButtonMap", "ButtonMapId-": 5001, "ActivityId-": 100, ButtonMapIdentifier: "16414Activity100",
          "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001, Sequences: [],
          Buttons: [
            { __type: "HardRemoteButton", ButtonId: 2001, ButtonKey: "VolumeUp", ButtonState: 1, FunctionGroupType: 0, ButtonAction: null, ButtonLongPressAction: null, ButtonDoublePressAction: null },
            { __type: "HardRemoteButton", ButtonId: 2002, ButtonKey: "Number1", ButtonState: 1, FunctionGroupType: 2, ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "1", "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 }, ButtonLongPressAction: null, ButtonDoublePressAction: null },
          ],
        },
        {
          __type: "ActivityButtonMap", "ButtonMapId-": 5002, "ActivityId-": 100, ButtonMapIdentifier: "16417Activity100",
          "RemoteId-": 8001, "SurfaceId-": 7101, "ButtonMapSurfaceId-": 7101, Sequences: [],
          Buttons: [
            { __type: "SoftRemoteButton", ButtonId: 2011, FunctionGroupType: 0, ButtonState: 1, TextOnRemote: "Custom", MenuItem: { IndexInMenu: 0, MenuName: "Activity.100" }, ButtonAction: null, ButtonLongPressAction: null, ButtonDoublePressAction: null },
            { __type: "SoftRemoteButton", ButtonId: 2012, FunctionGroupType: 2, ButtonState: 1, TextOnRemote: "1", MenuItem: { IndexInMenu: 0, MenuName: "Activity.100" }, ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "1", "FunctionId-": 0, Order: 0, EventType: 0, Id: 0 }, ButtonLongPressAction: null, ButtonDoublePressAction: null },
          ],
        },
        {
          __type: "RootButtonMap", "ButtonMapId-": 5000, ButtonMapIdentifier: "16414Root",
          "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001,
          Buttons: [
            { __type: "HardRemoteButton", ButtonId: 2099, ButtonKey: "WatchTVActivity", ButtonState: 1, FunctionGroupType: 0, ButtonAction: { __type: "ButtonActivityAction", "ActivityId-": 100, Order: 0, EventType: 1, Id: 0 }, ButtonLongPressAction: null, ButtonDoublePressAction: null },
          ],
        },
      ],
    },
    functionList: { FunctionMaps: [{ __type: "ActivityFunctionMap", "ActivityId-": 100, UIModeName: "Functions.UserConfigurator.100", FunctionGroups: [] }] },
    deviceList: {
      DevicesWithFeatures: [
        { Device: { "Id-": 10, Name: "LG TV", Transport: 1 }, Commands: [{ Name: "1", "FunctionId-": 0 }, { Name: "VolumeUp", "FunctionId-": 0 }, { Name: "Home", "FunctionId-": 0 }, { Name: "PowerToggle", "FunctionId-": 0 }] },
      ],
    },
  };
}

function wireHubFetch(seed, hubModule) {
  let server = structuredClone(seed);
  const saves = [];
  globalThis.fetch = async (url, init = {}) => {
    const path = String(url).replace(/^https?:\/\/[^/]+/, "");
    const reply = (status, body) => ({
      ok: status >= 200 && status < 300,
      status,
      text: async () => JSON.stringify(body),
      json: async () => body,
    });
    if (path === "/api/activity-config") return reply(200, { ...server, ok: true });
    if (path === "/api/remotes") return reply(200, { ok: true, remotes: [{ equadId: "16414" }, { equadId: "16417" }] });
    if (path === "/api/activity-save") {
      const body = JSON.parse(init.body);
      saves.push(body);
      server = { ...server, activityList: body.activityList, mapList: body.mapList, functionList: body.functionList, revision: `rev${saves.length + 1}` };
      return reply(200, { ok: true, revision: server.revision });
    }
    return reply(404, { ok: false });
  };
  hubModule.state.config = structuredClone(server);
  hubModule.state.configLoaded = true;
  hubModule.state.configError = null;
  return { getServer: () => server, saves };
}


/* Extra-only devices: a device used only by Extra buttons fills no role, so
   no role swap ever offers the retarget. The wizard must offer it where the
   Extra buttons are shown. */
describe("extra-only device retarget entry point", () => {
  let env;
  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  function extraConfig() {
    const config = migratedConfig({ includeUnmatched: true });
    const act = config.activityList.Activities.find((a) => a["Id-"] === WATCH_TV_ID);
    // Shield (BT) fills no role here: it is used only by Extra buttons.
    act.Roles = act.Roles.filter((r) => r["DeviceId-"] !== SHIELD_BT_ID);
    return config;
  }

  const settle = (ms = 30) => new Promise((r) => setTimeout(r, ms));
  const lastDialog = () => env.doc.querySelectorAll("dialog").at(-1);

  function answerOffer(value) {
    const dialog = lastDialog();
    assert.ok(dialog, "the Move offer sheet is shown");
    assert.match(dialog.textContent, /Move matching commands to Nvidia Shield \(ADB\) on save\? Others stay on Nvidia Shield \(BT\)\./);
    dialog.returnValue = value;
    dialog.close();
  }

  async function chooseReplacement(section) {
    const move = section.querySelector(`[data-extra-move="${SHIELD_BT_ID}"]`);
    assert.ok(move, "Extra-only device offers the retarget");
    assert.equal(section.querySelector(`[data-extra-move="${LG_IR_ID}"]`), null, "a role device gets no Extra offer");
    move.click();
    const row = env.doc.querySelectorAll("[data-move-to]").find((r) => r.dataset.moveTo === String(SHIELD_ADB_ID));
    assert.ok(row, "the replacement device can be chosen");
    row.click();
  }

  async function mountWizard(seed) {
    const hub = await import("../public/js/state.js");
    const { createWizardView } = await import("../public/js/views/wizard.js");
    const wire = wireHubFetch(seed, hub);
    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    await createWizardView(section).onShow({ args: [String(WATCH_TV_ID)] });
    section.querySelector('[data-go="3"]').click();
    return { section, wire };
  }


  function assertMoved(server) {
    const map = server.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${WATCH_TV_ID}`);
    const up = map.Buttons.find((b) => b.ButtonKey === "DirectionUp");
    assert.equal(up.ButtonAction["DeviceId-"], SHIELD_ADB_ID);
    assert.equal(up.ButtonAction["FunctionId-"], 401);
    const sleep = map.Buttons.find((b) => b.ButtonKey === "Sleep");
    assert.equal(sleep.ButtonAction["DeviceId-"], SHIELD_BT_ID, "unmatched command stays on the old device");
    assert.equal(sleep.ButtonAction.CommandName, "BtSleep");
    const fn = server.functionList.FunctionMaps.find((m) => m["ActivityId-"] === WATCH_TV_ID);
    assert.deepEqual(fn.FunctionGroups.find((g) => g.Name === "NavigationBasic").Functions.map((f) => f["DeviceId-"]), [SHIELD_ADB_ID, SHIELD_ADB_ID]);
    const other = server.mapList.ButtonMaps.find((m) => m["ActivityId-"] === WATCH_MOVIE_ID);
    assert.equal(other.Buttons[0].ButtonAction["DeviceId-"], LG_IR_ID, "other activities are untouched");
  }

  it("wizard: accepting Move retargets the Extra-only device's buttons and lists the unmatched leftover", async () => {
    const { section, wire } = await mountWizard(extraConfig());
    await chooseReplacement(section);
    answerOffer("1");
    section.querySelector('[data-go="4"]').click();
    section.querySelector('[data-act="next"]').click();
    await settle();
    assertMoved(wire.getServer());
    const kept = env.doc.querySelectorAll("dialog").find((d) => d.textContent.includes("Commands kept"));
    assert.ok(kept, "the leftover list is shown after save");
    assert.match(kept.textContent, /Kept on Nvidia Shield \(BT\) \(not on Nvidia Shield \(ADB\)\): BtSleep\./);
  });

  it("wizard: declining the offer changes nothing", async () => {
    const { section, wire } = await mountWizard(extraConfig());
    await chooseReplacement(section);
    answerOffer("");
    section.querySelector('[data-go="4"]').click();
    section.querySelector('[data-act="next"]').click();
    await settle();
    const map = wire.getServer().mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${WATCH_TV_ID}`);
    assert.equal(map.Buttons.find((b) => b.ButtonKey === "DirectionUp").ButtonAction["DeviceId-"], SHIELD_BT_ID);
    assert.equal(env.doc.querySelectorAll("dialog").some((d) => d.textContent.includes("Commands kept")), false);
  });

});
