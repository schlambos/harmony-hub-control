import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import {
  DIAGNOSTICS_POLL_MS,
  DIAGNOSTICS_STEPS,
  DIAGNOSTICS_VERDICT_CODES,
  PAIRING_STEPS,
  RF_SLOTS,
  SCREEN_PROVISIONING_STEPS,
  SCREEN_SKIN_IDS,
  ACCOUNT_CONFLICT_STEP,
  CRADLE_STEP,
  REMOTE_FIRMWARE_NOTE,
  addedScreenRemotes,
  firstSyncGuidance,
  isScreenRemote,
  activityButtonsSaveOutcome,
  buildActivityButtonsMapList,
  buildDiagnosticsReport,
  diagnosticsCaptureStatus,
  diagnosticsChecks,
  diagnosticsPollDelay,
  diagnosticsReportFilename,
  diagnosticsRepair,
  diagnosticsDoctorLog,
  diagnosticsVerdict,
  CRADLE_SEQUENCE,
  maskLine,
  keyComparison,
  pairOutcome,
  parseRfInfo,
  hasActivityButtons,
  readActivityButtons,
  rootMapId,
  remoteKindName,
  remoteDiagnosticsNotice,
  remoteDiagnosticsSections,
  remoteTime,
  remoteModels,
  multiRemoteStatus,
  pairedMessage,
} from "../public/js/views/remotes-model.js";
import { validateMapList } from "../public/js/views/remote-model.js";
import { deleteActivityResources } from "../public/js/wizard-model.js";

const fixture = JSON.parse(readFileSync(new URL("../fixtures/activity-config.json", import.meta.url), "utf8"));
const config = () => structuredClone(fixture);
const mapOf = (cfg, id) => cfg.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === id);
const ids = fixture.activityList.Activities.map((a) => String(a["Id-"]));
/* The fixture's root map still starts an activity it no longer has. */
const withoutDeleted = () => {
  const cfg = config();
  for (const button of mapOf(cfg, "16414Root").Buttons) {
    for (const field of ["ButtonAction", "ButtonLongPressAction"]) {
      if (button[field] && !ids.includes(String(button[field]["ActivityId-"]))) button[field] = null;
    }
  }
  return cfg;
};

/* hal's rf.info answer: [slot, EquadID, RFID, SkinId] per paired remote. */
const rfInfo = (devices, code = 200) => JSON.stringify({
  id: 1,
  data: {
    EquadID: "34827",
    RFID: "9000000001",
    Devices: devices.map(([slot, equad, rfid, skin = ""]) => ({ EquadID: equad, SkinId: skin, DeviceIndex: String(slot), RFID: rfid })),
    DeviceCount: devices.length,
  },
  code,
});
const SMART = [1, "16414", "1000000001"];
const TOUCH = [2, "16417", "2000000001", "99"];
const NEW_SMART = [3, "16414", "3000000003"];
const pairReply = (slot, equad) => JSON.stringify({ id: 1, data: { DeviceIndex: String(slot), EquadID: equad, RFID: "x", SkinId: "" }, code: 200 });

describe("parseRfInfo", () => {
  it("lists remotes by slot with their kind", () => {
    const parsed = parseRfInfo(rfInfo([TOUCH, SMART]));
    assert.deepEqual(parsed.remotes.map((r) => [r.slot, r.equadId, r.name, r.short, r.role]), [
      [1, "16414", "Harmony Smart Control remote", "Smart Control", "no-screen"],
      [2, "16417", "Harmony Touch", "Touch", "screen"],
    ]);
    assert.equal(parsed.hub.equadId, "34827");
  });

  it("gives every kind a role, so the page offers only what fits it", () => {
    const parsed = parseRfInfo(rfInfo([[1, "16417", "5", "104"], [2, "16422", "6"], [3, "16420", "7"], [4, "16999", "8"]]));
    assert.deepEqual(parsed.remotes.map((r) => [r.name, r.short, r.role]), [
      ["Harmony remote with a screen", "screen remote", "screen"],
      ["Harmony Companion remote", "Companion", "no-screen"],
      ["Harmony keyboard", "keyboard", "other"],
      ["Unknown remote (EquadID 16999)", "remote", "other"],
    ]);
    assert.equal(parsed.remotes[0].skinId, "104");
  });

  it("knows the Smart Control's pairing steps and no unproven ones", () => {
    assert.deepEqual(Object.keys(PAIRING_STEPS).sort(), ["16414", "16417"]);
    assert.match(PAIRING_STEPS[16414], /Menu and Mute/);
    assert.match(PAIRING_STEPS[16417], /Menu and Mute/);
  });

  it("names every screen-remote skin the shared firmware ships", () => {
    for (const skin of ["99", "100", "102", "105", "108", "111", "112"]) {
      assert.match(remoteKindName("16417", skin), /Harmony/);
      assert.notEqual(remoteKindName("16417", skin), "Harmony remote with a screen");
    }
    assert.equal(remoteKindName("16417", "99"), "Harmony Touch");
    assert.equal(remoteKindName("16417", "100"), "Harmony Ultimate");
    assert.equal(remoteKindName("16417", "102"), "Harmony Ultimate One");
    assert.equal(remoteKindName("16417", "5"), "Harmony remote with a screen");
    assert.equal(remoteKindName("16999"), "Unknown remote (EquadID 16999)");
  });

  it("says what a screen remote needs after pairing: charger, restart, reset", () => {
    assert.ok(Array.isArray(SCREEN_PROVISIONING_STEPS) && SCREEN_PROVISIONING_STEPS.length >= 3);
    const all = SCREEN_PROVISIONING_STEPS.join(" ");
    assert.match(all, /cradle|charger/);
    assert.match(all, /15 seconds/);
    assert.match(all, /Off and Menu/);
  });

  it("reads codex_hal_ltcp output with noise before the JSON", () => {
    assert.equal(parseRfInfo(`warning\n${rfInfo([SMART])}`).remotes.length, 1);
  });

  it("refuses failed or unreadable replies", () => {
    assert.equal(parseRfInfo(rfInfo([SMART], 500)), null);
    assert.equal(parseRfInfo("decode_ltcp_payload failed (raw_len=0)"), null);
    assert.equal(parseRfInfo(""), null);
  });

  it("names screen remotes by skin and unknown kinds honestly", () => {
    assert.equal(remoteKindName("16417", "99"), "Harmony Touch");
    assert.equal(remoteKindName("16417", "5"), "Harmony remote with a screen");
    assert.equal(remoteKindName("16999"), "Unknown remote (EquadID 16999)");
  });
});

describe("pairOutcome", () => {
  it("reports a new Smart Control and the older one hal replaced, Touch kept", () => {
    const outcome = pairOutcome({
      before: rfInfo([SMART, TOUCH]),
      after: rfInfo([TOUCH, NEW_SMART]),
      pair: pairReply(3, "16414"),
    });
    assert.equal(outcome.status, "paired");
    assert.deepEqual(outcome.added.map((r) => r.slot), [3]);
    assert.deepEqual(outcome.replaced.map((r) => r.slot), [1]);
    assert.deepEqual(outcome.lost, []);
    assert.ok(outcome.remotes.some((r) => r.equadId === "16417"));
  });

  it("flags a remote of another kind that disappeared", () => {
    const outcome = pairOutcome({ before: rfInfo([SMART, TOUCH]), after: rfInfo([NEW_SMART]) });
    assert.equal(outcome.status, "lost");
    assert.deepEqual(outcome.lost.map((r) => r.equadId), ["16417"]);
  });

  it("tells an already-paired remote from a window nobody used", () => {
    const same = { before: rfInfo([SMART, TOUCH]), after: rfInfo([SMART, TOUCH]) };
    assert.equal(pairOutcome({ ...same, pair: pairReply(1, "16414") }).status, "already");
    // hal's answer when a remote re-pairs into its own slot (hardware, 2026-10-31).
    assert.equal(pairOutcome({ ...same, pair: JSON.stringify({ id: 1, code: 200 }) }).status, "already");
    assert.equal(pairOutcome({ ...same, pair: "decode_ltcp_payload failed" }).status, "timeout");
    assert.equal(pairOutcome({ ...same, pair: JSON.stringify({ id: 1, code: 500 }) }).status, "timeout");
  });

  it("treats the same slot with another radio ID as a change", () => {
    const outcome = pairOutcome({ before: rfInfo([SMART, TOUCH]), after: rfInfo([[1, "16414", "5"], TOUCH]) });
    assert.equal(outcome.status, "paired");
    assert.deepEqual(outcome.replaced.map((r) => r.rfid), ["1000000001"]);
  });

  it("is unknown when either table couldn't be read", () => {
    assert.equal(pairOutcome({ before: rfInfo([SMART]), after: "no response" }).status, "unknown");
    assert.equal(pairOutcome({}).status, "unknown");
  });

  it("with multi-remote, a second Smart Control joins the first and shares its buttons", () => {
    const outcome = pairOutcome({
      before: rfInfo([SMART, TOUCH]),
      after: rfInfo([SMART, TOUCH, NEW_SMART]),
      pair: pairReply(3, "16414"),
    });
    assert.equal(outcome.status, "paired");
    assert.deepEqual(outcome.added.map((r) => r.slot), [3]);
    assert.deepEqual(outcome.replaced, []);
    assert.deepEqual(outcome.sharing.map((r) => r.slot), [3]);
  });

  it("a remote of a new model shares nothing", () => {
    const outcome = pairOutcome({ before: rfInfo([SMART]), after: rfInfo([SMART, TOUCH]), pair: pairReply(2, "16417") });
    assert.deepEqual(outcome.sharing, []);
    assert.deepEqual(pairOutcome({}).sharing, []);
  });
});

describe("remoteModels", () => {
  it("groups remotes of one model, in slot order", () => {
    const remotes = parseRfInfo(rfInfo([SMART, TOUCH, NEW_SMART])).remotes;
    const models = remoteModels(remotes);
    assert.deepEqual(models.map((m) => [m.equadId, m.slots]), [["16414", [1, 3]], ["16417", [2]]]);
    assert.equal(models[0].short, "Smart Control");
  });

  it("is empty without remotes, and the radio has 6 slots", () => {
    assert.deepEqual(remoteModels(undefined), []);
    assert.equal(RF_SLOTS, 6);
  });
});

describe("activity buttons", () => {
  it("reads press and long press, flagging deleted activities", () => {
    const { hasRoot, rows } = readActivityButtons(config());
    assert.equal(hasRoot, true);
    const tv = rows.find((r) => r.key === "WatchTVActivity");
    assert.equal(tv.press, "48113644");
    assert.equal(tv.longPress, "48113650");
    const music = rows.find((r) => r.key === "MusicActivity");
    assert.deepEqual(music.missing, [music.press]);
    assert.ok(!ids.includes(music.press));
  });

  it("writes only the actions that change and keeps every other map", () => {
    const cfg = config();
    const before = structuredClone(cfg.mapList);
    const rows = [{ key: "MusicActivity", press: ids[0], longPress: "" }, { key: "MovieActivity", press: null, longPress: null }];
    const { mapList, changed } = buildActivityButtonsMapList(cfg, rows);
    assert.equal(changed, true);
    assert.deepEqual(cfg.mapList, before, "input untouched");
    const root = mapOf({ mapList }, rootMapId("16414"));
    const music = root.Buttons.find((b) => b.ButtonKey === "MusicActivity");
    const oldMusic = mapOf(fixture, rootMapId("16414")).Buttons.find((b) => b.ButtonKey === "MusicActivity");
    assert.equal(music.ButtonId, oldMusic.ButtonId);
    assert.deepEqual(music.ButtonAction, { __type: "ButtonActivityAction", "ActivityId-": Number(ids[0]), Order: 0, EventType: 1, Id: 0 });
    assert.equal(music.ButtonLongPressAction, null);
    for (const key of ["WatchTVActivity", "MovieActivity"]) {
      assert.deepEqual(root.Buttons.find((b) => b.ButtonKey === key), mapOf(fixture, rootMapId("16414")).Buttons.find((b) => b.ButtonKey === key));
    }
    for (const map of mapList.ButtonMaps) {
      if (map.ButtonMapIdentifier !== rootMapId("16414")) assert.deepEqual(map, mapOf(fixture, map.ButtonMapIdentifier));
    }
    assert.deepEqual(validateMapList(mapList), []);
  });

  it("reports no change when the rows match the hub", () => {
    const cfg = withoutDeleted();
    const rows = readActivityButtons(cfg).rows;
    assert.deepEqual(rows.flatMap((r) => r.missing), []);
    assert.equal(buildActivityButtonsMapList(cfg, rows).changed, false);
  });

  it("clears a button left on a deleted activity (the hub refuses one)", () => {
    const rows = readActivityButtons(config()).rows;
    const { mapList, changed } = buildActivityButtonsMapList(config(), rows);
    assert.equal(changed, true);
    const root = mapOf({ mapList }, rootMapId("16414"));
    assert.equal(root.Buttons.find((b) => b.ButtonKey === "MusicActivity").ButtonAction, null);
    assert.deepEqual(readActivityButtons({ ...config(), mapList }).rows.flatMap((r) => r.missing), []);
    assert.equal(activityButtonsSaveOutcome({ ...config(), mapList }, rows, rows), "saved");
  });

  it("refuses a new choice the hub doesn't have", () => {
    assert.throws(() => buildActivityButtonsMapList(config(), [{ key: "WatchTVActivity", press: "1", longPress: null }]), /no longer exists/);
  });

  it("makes 16414Root with the Smart Control surface when the hub has none", () => {
    const cfg = config();
    cfg.mapList.ButtonMaps = cfg.mapList.ButtonMaps.filter((m) => m.ButtonMapIdentifier !== rootMapId("16414"));
    const { mapList, changed } = buildActivityButtonsMapList(cfg, [{ key: "WatchTVActivity", press: ids[1], longPress: "" }]);
    assert.equal(changed, true);
    const root = mapOf({ mapList }, rootMapId("16414"));
    const surface = mapOf(fixture, `16414Activity${ids[0]}`);
    assert.equal(root.__type, "RootButtonMap");
    assert.equal(root["SurfaceId-"], surface["SurfaceId-"]);
    assert.equal(root["RemoteId-"], surface["RemoteId-"]);
    assert.ok(root["ButtonMapId-"] > 0);
    assert.deepEqual(root.Buttons.map((b) => [b.ButtonKey, b.__type, b.ButtonAction["ActivityId-"]]), [["WatchTVActivity", "HardRemoteButton", Number(ids[1])]]);
    assert.deepEqual(validateMapList(mapList), []);
    const nothing = buildActivityButtonsMapList(cfg, [{ key: "WatchTVActivity", press: "", longPress: "" }]);
    assert.equal(nothing.changed, false);
    assert.equal(mapOf(nothing, rootMapId("16414")), undefined);
  });

  /* A hub with a Companion (16422): its own root map, from Logitech's app,
     on its own surface (issue #79). */
  const withCompanionRoot = () => {
    const cfg = withoutDeleted();
    const root = structuredClone(mapOf(cfg, "16414Root"));
    root.ButtonMapIdentifier = "16422Root";
    root["ButtonMapId-"] = 72000000;
    root["RemoteId-"] = 4242;
    root.Buttons = root.Buttons.map((b, i) => ({ ...b, ButtonId: 72000100 + i }));
    const tv = root.Buttons.find((b) => b.ButtonKey === "WatchTVActivity");
    tv.ButtonAction = { __type: "ButtonActivityAction", "ActivityId-": Number(ids[2]), Order: 0, EventType: 1, Id: 0 };
    cfg.mapList.ButtonMaps.push(root);
    return cfg;
  };

  it("reads and writes a Companion's own root map, never the Smart Control's", () => {
    const cfg = withCompanionRoot();
    assert.equal(readActivityButtons(cfg, "16422").rows.find((r) => r.key === "WatchTVActivity").press, ids[2]);
    assert.notEqual(readActivityButtons(cfg, "16414").rows.find((r) => r.key === "WatchTVActivity").press, ids[2]);
    const rows = [{ key: "WatchTVActivity", press: ids[3], longPress: ids[1] }];
    const { mapList, changed } = buildActivityButtonsMapList(cfg, rows, "16422");
    assert.equal(changed, true);
    const tv = mapOf({ mapList }, "16422Root").Buttons.find((b) => b.ButtonKey === "WatchTVActivity");
    assert.equal(tv.ButtonAction["ActivityId-"], Number(ids[3]));
    assert.equal(tv.ButtonLongPressAction["ActivityId-"], Number(ids[1]));
    assert.equal(tv.ButtonId, 72000100 + mapOf(cfg, "16422Root").Buttons.indexOf(mapOf(cfg, "16422Root").Buttons.find((b) => b.ButtonKey === "WatchTVActivity")));
    for (const map of mapList.ButtonMaps) {
      if (map.ButtonMapIdentifier !== "16422Root") assert.deepEqual(map, mapOf(cfg, map.ButtonMapIdentifier), map.ButtonMapIdentifier);
    }
    assert.deepEqual(validateMapList(mapList), []);
    assert.equal(activityButtonsSaveOutcome({ ...cfg, mapList }, readActivityButtons(cfg, "16422").rows, rows, "16422"), "saved");
    assert.equal(activityButtonsSaveOutcome(cfg, readActivityButtons(cfg, "16422").rows, rows, "16422"), "unchanged");
  });

  it("makes a Companion's root map on its own surface when it has none", () => {
    const cfg = withCompanionRoot();
    cfg.mapList.ButtonMaps = cfg.mapList.ButtonMaps.filter((m) => m.ButtonMapIdentifier !== "16422Root");
    cfg.mapList.ButtonMaps.push({ ...structuredClone(mapOf(cfg, `16414Activity${ids[0]}`)), ButtonMapIdentifier: `16423Activity${ids[0]}`, "RemoteId-": 4343, "ButtonMapId-": 73000000, Buttons: [] });
    const { mapList } = buildActivityButtonsMapList(cfg, [{ key: "MovieActivity", press: ids[0], longPress: "" }], "16423");
    const root = mapOf({ mapList }, "16423Root");
    assert.equal(root.__type, "RootButtonMap");
    assert.equal(root["RemoteId-"], 4343);
    assert.deepEqual(mapOf({ mapList }, "16414Root"), mapOf(cfg, "16414Root"));
  });

  it("knows which remotes have activity buttons", () => {
    assert.deepEqual(["16414", "16417", "16420", "16422", "16423"].map(hasActivityButtons), [true, false, false, true, true]);
    assert.equal(rootMapId("16423"), "16423Root");
  });

  it("deleting an activity clears the buttons that start it", () => {
    const cfg = withoutDeleted();
    const tv = ids[0];
    const { activityList, mapList } = deleteActivityResources(cfg, tv);
    assert.ok(!activityList.Activities.some((a) => String(a["Id-"]) === tv));
    const root = mapOf({ mapList }, rootMapId("16414"));
    const button = root.Buttons.find((b) => b.ButtonKey === "WatchTVActivity");
    assert.equal(button.ButtonAction, null, "the press that started it is gone");
    assert.equal(String(button.ButtonLongPressAction["ActivityId-"]), ids[1], "the long press to another activity stays");
    assert.equal(root.Buttons.length, mapOf(cfg, rootMapId("16414")).Buttons.length, "root buttons stay");
    const left = JSON.stringify(mapList);
    assert.ok(!left.includes(`"ActivityId-":${tv}`), "nothing names the deleted activity");
  });

  it("deleting an activity drops an activity-map button that only started it", () => {
    const cfg = withoutDeleted();
    const touch = mapOf(cfg, `16417Activity${ids[1]}`);
    touch.Buttons.push({
      ButtonId: 1999999999,
      __type: "SoftRemoteButton",
      ButtonAction: { __type: "ButtonActivityAction", "ActivityId-": Number(ids[2]), Order: 0 },
      ButtonLongPressAction: null,
      ButtonDoublePressAction: null,
      MenuItem: { IndexInMenu: 40, MenuName: `Activity.${ids[1]}` },
    });
    const { mapList } = deleteActivityResources(cfg, ids[2]);
    const after = mapOf({ mapList }, `16417Activity${ids[1]}`);
    assert.ok(!after.Buttons.some((b) => b.ButtonId === 1999999999));
    assert.equal(after.Buttons.length, touch.Buttons.length - 1);
  });

  it("judges a save the hub didn't confirm", () => {
    const base = readActivityButtons(config()).rows;
    const sent = [{ key: "MusicActivity", press: ids[0], longPress: null }];
    const saved = { ...config(), mapList: buildActivityButtonsMapList(config(), sent).mapList };
    assert.equal(activityButtonsSaveOutcome(saved, base, sent), "saved");
    assert.equal(activityButtonsSaveOutcome(config(), base, sent), "unchanged");
    const other = { ...config(), mapList: buildActivityButtonsMapList(config(), [{ key: "MusicActivity", press: ids[1], longPress: null }]).mapList };
    assert.equal(activityButtonsSaveOutcome(other, base, sent), "changed");
  });
});

describe("keys on both remotes", () => {
  const command = (device, name) => ({ "DeviceId-": device, __type: "ButtonCommandAction", "FunctionId-": 0, Order: 0, CommandName: name, EventType: 1, Id: 0 });
  const hard = (key, action, extra = {}) => ({ ButtonId: 0, __type: "HardRemoteButton", ButtonAction: action, ButtonDoublePressAction: null, FunctionGroupType: 0, ButtonState: 1, ButtonKey: key, ButtonLongPressAction: null, ...extra });
  const activityMap = (equad, activityId, buttons, sequences = []) => ({
    "ButtonMapId-": equad === "16414" ? 60000001 : 60000002,
    "ActivityId-": Number(activityId),
    Buttons: buttons,
    "ButtonMapSurfaceId-": 1,
    "RemoteId-": 2,
    __type: "ActivityButtonMap",
    ButtonMapIdentifier: `${equad}Activity${activityId}`,
    DateModified: "/Date(0+0000)/",
    Sequences: sequences,
    "SurfaceId-": 1,
  });
  const graph = () => ({
    activityList: { Activities: [{ "Id-": 7, Name: "Lounge", ActivityOrder: 1 }, { "Id-": 8, Name: "Radio", ActivityOrder: 0 }] },
    mapList: {
      ButtonMaps: [
        activityMap("16414", 7, [
          hard("Menu", command(1, "Menu"), { ButtonId: 1878030001 }),
          hard("Number1", command(1, "1"), { ButtonId: 1878030002, FunctionGroupType: 2 }),
          hard("Play", command(1, "Play"), { ButtonId: 1878030003 }),
          hard("Info", command(1, "Info"), { ButtonId: 1878030004 }),
          hard("Exit", { __type: "ButtonSequenceAction", SequenceId: 9, Order: 0 }, { ButtonId: 1878030005 }),
        ], [{ SequenceId: 9, Name: "Exit twice", Actions: [] }]),
        activityMap("16417", 7, [
          hard("Menu", command(1, "Menu"), { ButtonId: 1878030101 }),
          hard("Play", command(2, "Play"), { ButtonId: 1878030102 }),
          hard("Select", command(1, "OK"), { ButtonId: 1878030103 }),
          hard("DVR", command(1, "Recordings"), { ButtonId: 1878030104 }),
          hard("Guide", { __type: "ButtonSequenceAction", SequenceId: 5, Order: 0 }, { ButtonId: 1878030105 }),
          hard("Stop", null, { ButtonId: 1878030106 }),
          { ButtonId: 1878030107, __type: "SoftRemoteButton", ButtonAction: command(1, "Netflix"), MenuItem: { IndexInMenu: 0, MenuName: "Activity.7" } },
        ], [{ SequenceId: 5, Name: "Guide twice", Actions: [] }]),
        activityMap("16417", 8, [hard("Play", command(3, "Play"), { ButtonId: 1878030201 })]),
      ],
    },
  });

  it("lists, per activity, the keys where one remote differs from each other", () => {
    const [radio, lounge] = keyComparison(graph(), "16414", ["16417"]);
    assert.deepEqual([radio.name, radio.hasMap, radio.others[0].hasMap], ["Radio", false, true]);
    const [touch] = lounge.others;
    assert.deepEqual(touch.differ, ["Play"]);
    assert.deepEqual(touch.mineOnly, ["Exit", "Info"], "Number1 isn't compared: the Touch has no number keys");
    assert.deepEqual(touch.theirsOnly, ["Dvr", "Guide", "Select"], "in the Smart Control's spelling");
    const [, fromTouch] = keyComparison(graph(), "16417", ["16414"]);
    assert.deepEqual([fromTouch.others[0].mineOnly, fromTouch.others[0].theirsOnly], [["DVR", "Guide", "Select"], ["Exit", "Info"]]);
  });

  it("compares a Companion with the other remotes the same way", () => {
    const cfg = graph();
    const smart = cfg.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16414Activity7");
    cfg.mapList.ButtonMaps.push({ ...structuredClone(smart), ButtonMapIdentifier: "16422Activity7", Buttons: smart.Buttons.filter((b) => b.ButtonKey !== "Info") });
    const lounge = keyComparison(cfg, "16422", ["16414", "16417"]).find((p) => p.name === "Lounge");
    const [fromSmart, fromTouch] = lounge.others;
    assert.deepEqual([fromSmart.remote, fromSmart.differ, fromSmart.mineOnly, fromSmart.theirsOnly], ["16414", [], [], ["Info"]]);
    assert.deepEqual(fromTouch.differ, ["Play"]);
    assert.deepEqual(fromTouch.mineOnly, ["Exit"]);
  });

  it("finds the live fixture's maps", () => {
    const rows = keyComparison(config(), "16414", ["16417"]);
    assert.equal(rows.length, fixture.activityList.Activities.length);
    assert.ok(rows.filter((p) => p.hasMap && p.others[0].hasMap).length >= 4);
  });
});

describe("multiRemoteStatus", () => {
  it("says what the switch does now", () => {
    assert.equal(multiRemoteStatus(undefined), "Checking…");
    assert.equal(multiRemoteStatus(null), "Couldn't check this setting");
    assert.equal(multiRemoteStatus({ enabled: true, active: true, supported: true }), "On");
    assert.equal(multiRemoteStatus({ enabled: true, active: false, supported: true }), "On after the hub restarts");
    // Switched on, but the hub's hal changed (a firmware update): rcS.local won't bind the copy.
    assert.match(multiRemoteStatus({ enabled: true, active: false, supported: false }), /^Not available.*turn it off/);
    assert.equal(multiRemoteStatus({ enabled: false, active: true, supported: true }), "Off after the hub restarts");
    assert.equal(multiRemoteStatus({ enabled: false, active: false, supported: true }), "Off");
    assert.equal(multiRemoteStatus({ enabled: false, active: false, supported: false }), "Not available on this hub");
    assert.match(multiRemoteStatus({ enabled: false }, "restarting"), /Restarting the hub/);
    assert.equal(multiRemoteStatus({ enabled: false }, "saving"), "Saving…");
  });
});

describe("pairedMessage", () => {
  it("names the model and slot, and the twin it shares buttons with", () => {
    const outcome = pairOutcome({ before: rfInfo([SMART, TOUCH]), after: rfInfo([SMART, TOUCH, NEW_SMART]), pair: pairReply(3, "16414") });
    assert.equal(pairedMessage(outcome),
      "Harmony Smart Control remote paired in slot 3. It does the same as the Smart Control in slot 1: remotes of one model share their buttons.");
  });
  it("says which older remote a stock hub replaced", () => {
    const outcome = pairOutcome({ before: rfInfo([SMART, TOUCH]), after: rfInfo([TOUCH, NEW_SMART]), pair: pairReply(3, "16414") });
    assert.equal(pairedMessage(outcome), "Harmony Smart Control remote paired in slot 3. It replaced the older Smart Control in slot 1.");
  });
  it("covers a remote that was already paired, and stays quiet otherwise", () => {
    const same = { before: rfInfo([SMART]), after: rfInfo([SMART]) };
    assert.match(pairedMessage(pairOutcome({ ...same, pair: pairReply(1, "16414") })), /already paired/);
    assert.equal(pairedMessage(pairOutcome({ ...same, pair: JSON.stringify({ id: 1, code: 500 }) })), "");
    assert.equal(pairedMessage(null), "");
  });
  it("tells a screen remote to go on its cradle right away", () => {
    const outcome = pairOutcome({ before: rfInfo([SMART]), after: rfInfo([SMART, TOUCH]), pair: pairReply(2, "16417") });
    const message = pairedMessage(outcome);
    assert.match(message, /Harmony Touch paired in slot 2\./);
    assert.match(message, /Put the remote on its charging cradle now\./);
    assert.match(message, /asks the hub for its setup a few seconds after it feels charger power/);
  });
});

describe("first sync guidance", () => {
  const screenOutcome = () => pairOutcome({ before: rfInfo([SMART]), after: rfInfo([SMART, TOUCH]), pair: pairReply(2, "16417") });
  const noScreenOutcome = () => pairOutcome({ before: rfInfo([TOUCH]), after: rfInfo([TOUCH, NEW_SMART]), pair: pairReply(3, "16414") });
  const snap = (code) => ({ verdict: { code, title: "Hub title", detail: "Hub detail." }, capture: { state: code ? "running" : "idle" } });

  it("knows the seven screen skins", () => {
    assert.deepEqual(SCREEN_SKIN_IDS, [99, 100, 102, 105, 108, 111, 112]);
    assert.equal(isScreenRemote({ role: "screen", skinId: "111" }), true);
    assert.equal(isScreenRemote({ role: "no-screen", skinId: "0" }), false);
    assert.deepEqual(addedScreenRemotes(screenOutcome()).map((r) => r.short), ["Touch"]);
    assert.deepEqual(addedScreenRemotes(noScreenOutcome()), []);
  });

  it("stays quiet when no screen remote just paired", () => {
    assert.equal(firstSyncGuidance(noScreenOutcome(), snap("syncing")), null);
    assert.equal(firstSyncGuidance(null, null), null);
    assert.equal(firstSyncGuidance({}, null), null);
  });

  it("starts with the cradle step before any capture verdict", () => {
    for (const snapshot of [null, undefined, {}, snap("ready")]) {
      const guidance = firstSyncGuidance(screenOutcome(), snapshot);
      assert.equal(guidance.kind, "cradle");
      assert.match(guidance.text, /^Put the remote on its charging cradle now\./);
      assert.match(guidance.text, /lift it off first/);
    }
  });

  it("follows the diagnostics verdict while the capture runs", () => {
    assert.equal(firstSyncGuidance(screenOutcome(), snap("waiting")).kind, "waiting");
    assert.equal(firstSyncGuidance(screenOutcome(), snap("waiting_for_sync")).kind, "waiting");
    const syncing = firstSyncGuidance(screenOutcome(), snap("syncing"));
    assert.equal(syncing.kind, "syncing");
    assert.equal(syncing.title, "Syncing…");
    assert.match(syncing.text, /is syncing now/);
    assert.equal(firstSyncGuidance(screenOutcome(), snap("completed")).kind, "done");
  });

  it("says what to do for an account conflict", () => {
    const guidance = firstSyncGuidance(screenOutcome(), snap("account_conflict"));
    assert.equal(guidance.kind, "conflict");
    assert.match(guidance.text, /account conflict between your Harmony Remote and hub/);
    assert.match(guidance.text, /Factory-reset it|factory-reset it/);
    assert.match(guidance.text, /Off and Menu together for about 20 seconds/);
    assert.match(ACCOUNT_CONFLICT_STEP, /pair it again/);
  });

  it("tries the cradle before a factory reset for an account conflict (#380)", () => {
    assert.ok(ACCOUNT_CONFLICT_STEP.indexOf("lift it off") < ACCOUNT_CONFLICT_STEP.indexOf("factory-reset"));
  });

  it("the cradle order is the same in the web app, the desktop app and Android (#422, #402)", () => {
    assert.equal(CRADLE_SEQUENCE.length, 4);
    assert.match(CRADLE_SEQUENCE[0], /Menu and Mute/);
    assert.match(CRADLE_SEQUENCE[1], /Lift the remote off/);
    assert.match(CRADLE_SEQUENCE[2], /Set it back on the cradle/);
    const root = new URL("../../../", import.meta.url);
    const android = readFileSync(new URL("Android/app/src/main/kotlin/app/melodious/ScreenRemotePairingHelp.kt", root), "utf8");
    const desktop = readFileSync(new URL("desktop/src/wizard/flow.js", root), "utf8");
    for (const step of CRADLE_SEQUENCE) {
      assert.ok(android.includes(JSON.stringify(step).slice(1, -1)), `Android lacks: ${step}`);
      assert.ok(desktop.includes(step.replace(/"/g, "&quot;")) || desktop.includes(step), `desktop lacks: ${step}`);
    }
  });

  it("gives the next step and the firmware note when the remote never asks", () => {
    for (const code of ["never_asked", "stopped_before_sync", "sync_unfinished"]) {
      const guidance = firstSyncGuidance(screenOutcome(), snap(code));
      assert.equal(guidance.kind, "next", code);
      assert.match(guidance.text, /cradle/);
      assert.match(guidance.text, /Melodious does not update remote firmware/);
    }
    assert.match(REMOTE_FIRMWARE_NOTE, /does not update remote firmware/);
    assert.match(CRADLE_STEP, /charging cradle now/);
  });

  it("passes hub verdict text through for hub-side failures", () => {
    const guidance = firstSyncGuidance(screenOutcome(), snap("hub_state_invalid"));
    assert.equal(guidance.kind, "error");
    assert.equal(guidance.title, "Hub title");
    assert.equal(guidance.text, "Hub detail.");
  });

  it("also guides a screen remote that kept its slot", () => {
    const same = { before: rfInfo([TOUCH]), after: rfInfo([TOUCH]), pair: pairReply(2, "16417") };
    const outcome = pairOutcome(same);
    assert.equal(outcome.status, "already");
    assert.equal(firstSyncGuidance(outcome, null).kind, "cradle");
  });
});

/* -- Remote setup diagnostics -------------------------------------------------- */

const diagSnapshot = (overrides = {}) => ({
  ok: true,
  melodious: "2.6.0-rc1",
  firmware: "4.15.600",
  checks: {
    remotes: { read: true, pairingOpen: false, paired: [{ slot: 1, equadId: "16414", skinId: "0" }, { slot: 2, equadId: "16417", skinId: "112" }], screenRemotes: 1 },
    multiRemote: { enabled: false, active: false },
    twoScreen: "off",
    preferences: { read: true, mode: "number3", accountId: "present", discoveryServer: "stock" },
    statedigest: { read: true, isSetupComplete: "true", mode: "number3", accountId: "present", discoveryServer: "stock" },
    context: { present: true, indexed: true, setupSessionType0: "yes" },
  },
  capture: { state: "idle", startedAt: 0, elapsedSeconds: 0, maxSeconds: 300, remainingSeconds: 300, bytes: 0, maxBytes: 65536, lines: 0, markerSeen: false },
  events: { asked: false, answered: false, syncStarted: false, syncEnded: false, failed: 0, linkLoss: 0, linkEstablished: 0 },
  verdict: { code: "ready", title: "The hub's setup looks right", detail: "Start the check." },
  ...overrides,
});
const withChecks = (patch) => diagSnapshot({ checks: { ...diagSnapshot().checks, ...patch } });
const row = (snapshot, key) => diagnosticsChecks(snapshot).find((r) => r.key === key);

describe("diagnostics steps", () => {
  it("tell the person what to do, in order", () => {
    assert.equal(DIAGNOSTICS_STEPS.length, 3);
    assert.match(DIAGNOSTICS_STEPS[0], /Start/);
    assert.match(DIAGNOSTICS_STEPS[1], /15 seconds/);
    assert.match(DIAGNOSTICS_STEPS[1], /powered cradle/);
    assert.match(DIAGNOSTICS_STEPS[2], /Stop/);
  });
});

describe("diagnosticsVerdict", () => {
  const tones = {
    ready: "info",
    waiting: "pending",
    waiting_for_sync: "pending",
    syncing: "pending",
    completed: "ok",
    never_asked: "warn",
    stopped_before_sync: "warn",
    unchanged_no_sync: "warn",
    sync_unfinished: "warn",
    no_screen_remote: "warn",
    account_conflict: "error",
    hub_state_invalid: "error",
    fetch_failed: "error",
  };
  it("has a tone for every verdict the hub can send, and no others", () => {
    assert.deepEqual([...DIAGNOSTICS_VERDICT_CODES].sort(), Object.keys(tones).sort());
  });
  for (const [code, tone] of Object.entries(tones)) {
    it(`shows ${code} as ${tone} with the hub's own words`, () => {
      const v = diagnosticsVerdict(diagSnapshot({ verdict: { code, title: `Title for ${code}`, detail: `Detail for ${code}.` } }));
      assert.deepEqual(v, { code, tone, title: `Title for ${code}`, detail: `Detail for ${code}.`, pending: tone === "pending", repair: null });
    });
  }
  it("shows a verdict from a newer hub neutrally, and nothing when there is none", () => {
    const v = diagnosticsVerdict(diagSnapshot({ verdict: { code: "something_new", title: "New thing", detail: "Words." } }));
    assert.equal(v.tone, "info");
    assert.equal(v.title, "New thing");
    assert.equal(diagnosticsVerdict(diagSnapshot({ verdict: undefined })), null);
    assert.equal(diagnosticsVerdict(diagSnapshot({ verdict: { title: "No code" } })), null);
    assert.equal(diagnosticsVerdict(null), null);
    assert.equal(diagnosticsVerdict(diagSnapshot({ verdict: { code: "ready" } })).title, "Result");
  });
});

describe("Repair hub setup (#278)", () => {
  const screenOutcome = () => pairOutcome({ before: rfInfo([SMART]), after: rfInfo([SMART, TOUCH]), pair: pairReply(2, "16417") });
  const offer = { kind: "mode2", available: true, backup: "preferences.mode2.bak", steps: ["Save a copy.", "Change 2 to 3.", "Restart the hub once."], keeps: "Nothing else changes." };
  const mode2Snapshot = (repair) => diagSnapshot({
    checks: { ...diagSnapshot().checks, preferences: { read: true, mode: "number2", accountId: "present", discoveryServer: "stock" } },
    verdict: { code: "hub_state_invalid", title: "The hub's saved setup is not valid", detail: "Mode 2.", repair },
  });

  it("carries the hub's offer and its own steps", () => {
    assert.deepEqual(diagnosticsRepair(offer), { kind: "mode2", available: true, backup: "preferences.mode2.bak", steps: offer.steps, keeps: "Nothing else changes." });
    assert.deepEqual(diagnosticsVerdict(mode2Snapshot(offer)).repair, diagnosticsRepair(offer));
  });

  it("says it is not offered while the cloud blocker is off, with no steps to press", () => {
    assert.deepEqual(diagnosticsRepair({ kind: "mode2", available: false, reason: "cloud_blocker_off" }), { kind: "mode2", available: false, reason: "cloud_blocker_off" });
  });

  it("carries the hub doctor's offer (Sprint 3) the same way", () => {
    const doctor = { kind: "doctor", available: true, rules: ["mode"], steps: ["Set the setup mode to the number 3.", "Restart the hub once."], keeps: "Your remotes are not changed." };
    assert.deepEqual(diagnosticsRepair(doctor), { kind: "doctor", available: true, backup: "", steps: doctor.steps, keeps: doctor.keeps });
    assert.deepEqual(diagnosticsRepair({ kind: "doctor", available: false, reason: "cloud_blocker_off" }), { kind: "doctor", available: false, reason: "cloud_blocker_off" });
  });

  it("lists what the hub doctor changed, as the hub wrote it, newest last", () => {
    const lines = Array.from({ length: 12 }, (_, i) => `2026-12-13T21:0${i % 10}:00Z mode change ${i}`);
    assert.deepEqual(diagnosticsDoctorLog({ doctor: lines }), lines.slice(-10));
    assert.deepEqual(diagnosticsDoctorLog({}), []);
    assert.deepEqual(diagnosticsDoctorLog({ doctor: "x" }), []);
  });

  it("offers nothing for what it does not know, or an offer with no steps", () => {
    for (const bad of [undefined, null, "mode2", 3, {}, { kind: "other", available: true, steps: ["x"] }, { kind: "mode2", available: true }, { kind: "mode2", available: true, steps: [] }]) {
      assert.equal(diagnosticsRepair(bad), null, JSON.stringify(bad));
    }
  });

  it("shows mode 2 as a problem in the checks, in plain words", () => {
    const mode = row(mode2Snapshot(offer), "mode");
    assert.equal(mode.tone, "error");
    assert.match(mode.value, /^2, the mode of a hub set up as an Extender/);
    assert.match(mode.value, /needs the number 3/);
  });

  it("points the first-sync card at the repair only when it is on offer", () => {
    const withOffer = firstSyncGuidance(screenOutcome(), mode2Snapshot(offer));
    assert.equal(withOffer.kind, "error");
    assert.match(withOffer.text, /^Mode 2\. Open Remote setup diagnostics below and press Repair hub setup\.$/);
    const blocked = firstSyncGuidance(screenOutcome(), mode2Snapshot({ kind: "mode2", available: false, reason: "cloud_blocker_off" }));
    assert.equal(blocked.text, "Mode 2.");
    const none = firstSyncGuidance(screenOutcome(), mode2Snapshot(undefined));
    assert.equal(none.text, "Mode 2.");
  });

  it("never points other errors at it", () => {
    const other = diagSnapshot({ verdict: { code: "fetch_failed", title: "T", detail: "D.", repair: offer } });
    assert.equal(firstSyncGuidance(screenOutcome(), other).text, "D.");
  });
});

describe("diagnosticsChecks", () => {
  it("marks a sound hub ok all the way down", () => {
    const rows = diagnosticsChecks(diagSnapshot());
    assert.deepEqual(rows.filter((r) => r.tone === "error" || r.tone === "warn"), []);
    assert.equal(row(diagSnapshot(), "remotes").value, "Smart Control (slot 1), 950 (slot 2)");
    assert.equal(row(diagSnapshot(), "mode").value, "3");
    assert.equal(row(diagSnapshot(), "context").value, "Present and listed in the resource index");
    assert.equal(row(diagSnapshot(), "setupSession").value, "Type 0");
  });
  it("flags each way the saved setup can be wrong", () => {
    assert.equal(row(withChecks({ preferences: { read: true, mode: "string3", accountId: "present", discoveryServer: "stock" } }), "mode").tone, "error");
    assert.match(row(withChecks({ preferences: { read: true, mode: "string3", accountId: "present", discoveryServer: "stock" } }), "mode").value, /text "3"/);
    assert.equal(row(withChecks({ preferences: { read: true, mode: "missing", accountId: "present", discoveryServer: "stock" } }), "mode").value, "Not set");
    assert.equal(row(withChecks({ preferences: { read: true, mode: "other", accountId: "present", discoveryServer: "stock" } }), "mode").value, "Not 3");
    assert.deepEqual(row(withChecks({ preferences: { read: true, mode: "number3", accountId: "missing", discoveryServer: "stock" } }), "accountId"),
      { key: "accountId", label: "Account id", value: "Missing", tone: "error" });
    assert.equal(row(withChecks({ preferences: { read: true, mode: "number3", accountId: "present", discoveryServer: "custom" } }), "discoveryServer").value, "Not the stock address");
    assert.equal(row(withChecks({ preferences: { read: true, mode: "number3", accountId: "present", discoveryServer: "missing" } }), "discoveryServer").tone, "error");
    assert.match(row(withChecks({ statedigest: { read: true, isSetupComplete: "false" } }), "setupComplete").value, /Not set: a remote will not sync/);
    assert.match(row(withChecks({ statedigest: { read: true, isSetupComplete: "unknown" } }), "setupComplete").value, /Missing/);
    assert.equal(row(withChecks({ context: { present: false, indexed: false, setupSessionType0: "unknown" } }), "context").value, "Missing");
    assert.equal(row(withChecks({ context: { present: true, indexed: false, setupSessionType0: "yes" } }), "context").tone, "error");
    assert.equal(row(withChecks({ context: { present: true, indexed: true, setupSessionType0: "no" } }), "setupSession").tone, "error");
  });
  it("says so when a file was not read, instead of calling it fine", () => {
    const snap = withChecks({ preferences: { read: false }, statedigest: { read: false }, context: {} });
    assert.equal(row(snap, "mode").tone, "muted");
    assert.equal(row(snap, "setupComplete").tone, "muted");
    assert.equal(row(snap, "context").tone, "muted");
  });
  it("covers the radio: no remote with a screen, none, not answering, a pairing window, skipped during a check", () => {
    const only = (paired) => withChecks({ remotes: { read: true, pairingOpen: false, paired, screenRemotes: 0 } });
    assert.equal(row(only([{ slot: 1, equadId: "16414", skinId: "0" }]), "remotes").tone, "warn");
    assert.match(row(only([{ slot: 1, equadId: "16414", skinId: "0" }]), "remotes").value, /None has a screen/);
    assert.equal(row(only([]), "remotes").value, "None");
    assert.equal(row(withChecks({ remotes: { read: false, pairingOpen: false } }), "remotes").tone, "warn");
    assert.match(row(withChecks({ remotes: { read: false, pairingOpen: true } }), "remotes").value, /pairing window/);
    assert.match(row(withChecks({ remotes: { read: false, pairingOpen: false, skipped: true } }), "remotes").value, /while the check runs/);
    assert.equal(row(diagSnapshot({ checks: {} }), "remotes").value, "Not read");
  });
  it("reports multiple remotes and two screen remotes in words", () => {
    assert.equal(row(diagSnapshot(), "multiRemote").value, "Off");
    assert.equal(row(withChecks({ multiRemote: { enabled: true, active: true } }), "multiRemote").value, "On");
    assert.equal(row(withChecks({ multiRemote: { enabled: true, active: false } }), "multiRemote").value, "On after a restart");
    assert.equal(row(withChecks({ twoScreen: "on" }), "twoScreen").value, "On");
    assert.equal(row(withChecks({ twoScreen: "once" }), "twoScreen").value, "On for the next start");
  });
});

describe("diagnosticsCaptureStatus", () => {
  const cap = (over) => diagSnapshot({ capture: { ...diagSnapshot().capture, ...over } });
  it("describes each state of the capture", () => {
    assert.deepEqual(diagnosticsCaptureStatus(cap({ state: "running", remainingSeconds: 252, lines: 14 })),
      { running: true, state: "running", text: "Checking, 4:12 left, 14 lines kept" });
    assert.deepEqual(diagnosticsCaptureStatus(cap({ state: "stopped", elapsedSeconds: 61, lines: 1 })),
      { running: false, state: "stopped", text: "Stopped after 1:01, 1 line kept" });
    assert.equal(diagnosticsCaptureStatus(cap({ state: "timeout", elapsedSeconds: 300, lines: 0 })).text, "Finished after 5:00, 0 lines kept");
    assert.deepEqual(diagnosticsCaptureStatus(cap({ state: "done", elapsedSeconds: 72, lines: 18 })),
      { running: false, state: "done", text: "Finished early after 1:12, because the remote's sync ended, 18 lines kept" });
    assert.equal(diagnosticsCaptureStatus(cap({ state: "capped", lines: 480 })).text, "Stopped early: the capture reached its 64 KiB limit, 480 lines kept");
    assert.equal(diagnosticsCaptureStatus(cap({ state: "error", lines: 3 })).text, "The capture ended early, 3 lines kept");
    assert.equal(diagnosticsCaptureStatus(cap({ state: "idle" })).running, false);
    assert.deepEqual(diagnosticsCaptureStatus(undefined), { running: false, state: "unknown", text: "" });
  });
});

describe("diagnosticsPollDelay", () => {
  it("polls only while the capture runs", () => {
    const cap = (state) => diagSnapshot({ capture: { ...diagSnapshot().capture, state } });
    assert.equal(diagnosticsPollDelay(cap("running")), DIAGNOSTICS_POLL_MS);
    for (const state of ["idle", "stopped", "timeout", "done", "capped", "error"]) assert.equal(diagnosticsPollDelay(cap(state)), null, state);
    assert.equal(diagnosticsPollDelay(null), null);
    assert.equal(diagnosticsPollDelay(undefined), null);
  });
  it("is slow enough not to crowd the hub", () => {
    assert.ok(DIAGNOSTICS_POLL_MS >= 1500);
  });
});

describe("maskLine", () => {
  it("masks an email, a MAC, an IPv4 and a link-local IPv6 address", () => {
    assert.equal(maskLine("a person@example.invalid b"), "a <email> b");
    assert.equal(maskLine("with 02:00:5e:10:20:30 and 02-00-5E-10-20-31."), "with <mac> and <mac>.");
    assert.equal(maskLine("from 192.0.2.44:8088 to 10.1.2.3"), "from <ip>:8088 to <ip>");
    assert.equal(maskLine("via fe80::1c2d:3eff:fe4f:5061 up"), "via <ip> up");
  });
  it("leaves what is not one alone", () => {
    for (const keep of ["127.0.0.1", "10.0.0.256", "1.2.3", "4.15.330", "version 1.2.3.4.5", "at 09:15:02.101", "mode=3 accountId=present discoveryServer=stock isSetupComplete=true replyCode=200", "<ip> <mac> <email>"]) {
      assert.equal(maskLine(keep), keep);
    }
    assert.equal(maskLine(undefined), "");
  });
});

describe("buildDiagnosticsReport", () => {
  const now = new Date(Date.UTC(2026, 11, 11, 9, 5, 7));
  const lines = [
    "Dec 11 09:15:02.105 hubhost user.notice luaworks[326]: cs.c.engine [33]: processMessage(req): [ transport: ltcp ] [ id: 3 ] [ cmd: setup.account?getProvisionInfo ]",
    "Dec 11 09:15:02.109 hubhost user.notice luaworks[326]: codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200",
  ];
  const stopped = diagSnapshot({
    capture: { ...diagSnapshot().capture, state: "stopped", elapsedSeconds: 142, lines: 2 },
    events: { asked: true, answered: true, syncStarted: false, syncEnded: false, failed: 0, linkLoss: 1, linkEstablished: 1 },
    verdict: { code: "stopped_before_sync", title: "The hub answered, then the remote stopped", detail: "The remote asked for its setup and the hub answered." },
    lines,
  });
  it("holds the version, firmware, checks, verdict, capture and lines", () => {
    const { filename, text } = buildDiagnosticsReport(stopped, { now });
    assert.equal(filename, "melodious-remote-setup-20261211-090507.txt");
    assert.match(text, /^Melodious remote setup diagnostics\nCreated: 2026-12-11T09:05:07\.000Z\n/);
    assert.match(text, /Melodious on the hub: 2\.6\.0-rc1\nHub firmware: 4\.15\.600/);
    assert.match(text, /Verdict: The hub answered, then the remote stopped \(stopped_before_sync\)\nThe remote asked for its setup and the hub answered\./);
    assert.match(text, /Hub checks\n {2}Paired remotes: Smart Control \(slot 1\), 950 \(slot 2\)\n/);
    assert.match(text, / {2}Setup mode: 3\n/);
    assert.match(text, /Capture\n {2}Stopped after 2:22, 2 lines kept\n {2}Remote asked for its setup: yes\n {2}Hub answered: yes\n {2}Sync started: no, ended: no\n {2}Failed requests: 0, radio link losses: 1\n/);
    for (const line of lines) assert.ok(text.includes(line), line);
    assert.ok(text.endsWith("\n"));
  });
  it("masks a private value even if the hub let one through", () => {
    const leaked = diagSnapshot({
      lines: ["wlan0 02:00:5e:10:20:30 from person@example.invalid via 192.0.2.44 and 127.0.0.1", "fe80::1c2d:3eff:fe4f:5061"],
      firmware: "4.15.600 on 198.51.100.7",
    });
    const { text } = buildDiagnosticsReport(leaked, { now });
    for (const secret of ["02:00:5e:10:20:30", "person@example.invalid", "192.0.2.44", "198.51.100.7", "fe80::1c2d"]) {
      assert.ok(!text.includes(secret), `${secret} reached the report`);
    }
    assert.ok(text.includes("<mac> from <email> via <ip> and 127.0.0.1"));
  });
  it("reads only the fields it knows, so a stray id or credential in the answer cannot reach the file", () => {
    const hostile = diagSnapshot();
    hostile.checks.remotes.paired[0].rfid = "RFID-1234567";
    hostile.checks.preferences.authToken = "SECRETTOKEN";
    hostile.checks.preferences.rawAccountId = "ACCT-987654";
    hostile.checks.statedigest.discoveryUri = "https://example.invalid/private";
    hostile.hubId = "HUB-ID-555";
    hostile.verdict = { ...hostile.verdict, accountId: "ACCT-987654" };
    const { text } = buildDiagnosticsReport(hostile, { now });
    for (const secret of ["RFID-1234567", "SECRETTOKEN", "ACCT-987654", "example.invalid/private", "HUB-ID-555"]) {
      assert.ok(!text.includes(secret), `${secret} reached the report`);
    }
  });
  it("says so when no lines were kept, and when there is no verdict", () => {
    const { text } = buildDiagnosticsReport(diagSnapshot({ verdict: undefined }), { now });
    assert.match(text, /Verdict: none\n/);
    assert.match(text, /\(none\)\n$/);
  });
  it("stands up to an empty answer", () => {
    const { text } = buildDiagnosticsReport({}, { now });
    assert.match(text, /Melodious on the hub: unknown/);
    assert.match(text, /No capture/);
  });
  it("shows the hub uptime and free memory, flagging a recent restart (#525)", () => {
    const recent = diagSnapshot({
      hub: { uptimeSeconds: 253, memTotalKb: 32768, memFreeKb: 9216, memAvailableKb: 12288, restartedRecently: true },
    });
    assert.match(buildDiagnosticsReport(recent, { now }).text,
      /Hub uptime: 4 minutes \(the hub restarted about 4 minutes ago\)\nHub memory free: 12 MB of 32 MB\n/);
    const settled = diagSnapshot({
      hub: { uptimeSeconds: 90061, memTotalKb: 32768, memFreeKb: 9216, memAvailableKb: -1, restartedRecently: false },
    });
    assert.match(buildDiagnosticsReport(settled, { now }).text,
      /Hub uptime: 1 day 1 hour\nHub memory free: 9 MB of 32 MB\n/);
    assert.doesNotMatch(buildDiagnosticsReport(diagSnapshot(), { now }).text, /Hub uptime:/);
    const unknown = diagSnapshot({
      hub: { uptimeSeconds: -1, memTotalKb: -1, memFreeKb: -1, memAvailableKb: -1, restartedRecently: false },
    });
    assert.doesNotMatch(buildDiagnosticsReport(unknown, { now }).text, /Hub (uptime|memory)/);
  });
  it("names the file for the UTC time it was made", () => {
    assert.equal(diagnosticsReportFilename(new Date(Date.UTC(2027, 0, 2, 3, 4, 5))), "melodious-remote-setup-20270102-030405.txt");
  });
});

describe("remote read-back formatting", () => {
  const at = 1797691017;
  const reading = (value = null, status = "ok", code = 200, stamp = at) => ({ at: stamp, status, code, value });
  const digest = (role, configVersion, contentVersion, stateVersion, mode) => ({
    role, reading: reading(), configVersion, contentVersion, stateVersion,
    mode, syncStatus: 0, setupComplete: "true",
  });
  const remote = () => ({
    status: "ok",
    message: "Some committed etags differ; no sync was triggered.",
    startedAt: at,
    finishedAt: at,
    caps: { timeMs: 2000, hotTimeoutMs: 1500, indexBytes: 8192, smallBytes: 4096, maxWorkspaceBytes: 21505 },
    ping: reading("answered"),
    rf: {
      reading: reading(), linkLoss: 2, ioError: 0, timeout: 1, msgSeqError: 3,
      rxObjects: 40, txObjects: 35, slots: [{ slot: 2, link: 1 }], linkFlagAvailable: true,
    },
    divergence: {
      index: {
        role: "committed resource etags; raw values withheld, comparison only",
        remote: reading(), hub: reading(null, "ok", null), rawEtag: "RAW-ETAG-SECRET",
        match: "no", remoteRecords: 5, hubRecords: 5, matched: 3,
        different: 1, remoteOnly: 1, hubOnly: 1, unknown: 0,
        resources: [
          { name: "ActivityList", status: "match" },
          { name: "MapList", status: "different" },
          { name: "Context", status: "match" },
          { name: "Settings", status: "match" },
        ],
      },
      syncCounter: { role: "last successful sync time (remote local time)", reading: reading("Fri Dec 18 16:49:19 2026") },
      uiDigest: digest("remote UI copy (/data/luadraws/statedigest.json)", 752, 105, 0, 4),
      engineDigest: digest("remote engine copy (/data/luaworks/tasks/harmonywebservices/core/statedigest)", 82, 82, 71, null),
      hubDigest: digest("hub engine copy (/data/luaworks/tasks/harmonywebservices/core/statedigest)", 999, 888, 777, 3),
      cachedHub: {
        role: "cached hub record; it may describe a different hub", reading: reading(),
        fwVer: "4.15.600", skin: "0x6a", linkHw: "usb",
        serial_number: "SERIAL-SECRET", bt_addr: "02:00:5e:00:00:01",
      },
    },
    health: {
      batteryVoltage: reading("3.81"), fuelGaugeSoc: reading("20.3"),
      chargeCurrent: reading("0.28"), temperature: reading("34"), powerSource: reading("usb"),
      backlight: reading("22"), backlightMax: reading("31"), led: reading("14"), ledMax: reading("99"),
    },
    crashLogs: {
      reading: reading(),
      sizeReason: "Sizes are unknown: the stock directory listing has no size metadata. No crash log was opened or downloaded.",
      truncated: false,
      entries: [
        { name: "crashlog-ca0100007488266b.json", size: null, date: "2026-12-19T13:36:52Z", dateRole: "filename timestamp" },
        { name: "crashlog-9201000023b1186b.json", size: null, date: "2026-12-09T01:38:43Z", dateRole: "filename timestamp" },
      ],
    },
    exposure: {
      reading: reading("up"), status: "usb_ethernet",
      warning: "USB-Ethernet is active. Stock services on ports 5222 and 8088 listen on all interfaces. Use a trusted network only; no bind or firewall setting was changed.",
      services: [
        { port: 5222, bind: "0.0.0.0", owner: "luaworks XMPP" },
        { port: 8088, bind: "0.0.0.0", owner: "luaworks HBus HTTP/WebSocket/SSDP" },
      ],
    },
  });
  const section = (remoteValue, title) => remoteDiagnosticsSections(remoteValue).find((s) => s.title === title);
  const row = (remoteValue, title, label) => section(remoteValue, title)?.rows.find((r) => r.label === label);

  it("formats roles, comparisons, units, crash dates and both read times", () => {
    const value = remote();
    assert.equal(remoteTime(0), "time unknown");
    assert.equal(remoteTime(at), new Date(at * 1000).toISOString());
    assert.equal(remoteDiagnosticsNotice(value).tone, "warn");
    assert.match(row(value, "Divergence", "Remote committed etags vs hub current etags").value, /3 match · 1 differ · 1 only on remote · 1 only on hub/);
    assert.match(row(value, "Divergence", "Remote committed etags vs hub current etags").detail, /^Hub read /);
    assert.ok(section(value, "remote UI copy (/data/luadraws/statedigest.json)"));
    assert.ok(section(value, "remote engine copy (/data/luaworks/tasks/harmonywebservices/core/statedigest)"));
    assert.ok(section(value, "hub engine copy (/data/luaworks/tasks/harmonywebservices/core/statedigest)"));
    assert.ok(section(value, "cached hub record; it may describe a different hub"));
    assert.equal(row(value, "Health", "Battery voltage").value, "3.81 V");
    assert.equal(row(value, "Health", "Fuel-gauge SoC").value, "20.3 %");
    assert.equal(row(value, "Health", "Charge current").value, "0.28 A");
    assert.equal(row(value, "Health", "Temperature").value, "34 °C");
    assert.equal(row(value, "Health", "Backlight actual / maximum").value, "22 / 31");
    assert.match(row(value, "Health", "Backlight actual / maximum").detail, /actual .* · max /);
    assert.equal(row(value, "Health", "LED actual / maximum").value, "14 / 99");
    assert.match(row(value, "Crash logs", "crashlog-ca0100007488266b.json").value, /size unknown · 2026-12-19T13:36:52Z \(filename timestamp\)/);
    assert.match(section(value, "Crash logs").note, /No crash log was opened or downloaded/);
    assert.equal(section(value, "USB-Ethernet exposure").notices.length, 1);
    assert.match(row(value, "USB-Ethernet exposure", "Stock listeners").value, /5222 on 0\.0\.0\.0.*8088 on 0\.0\.0\.0/);
  });

  it("includes the sample in the report without raw etags or cached identifiers", () => {
    const { text } = buildDiagnosticsReport(diagSnapshot(), { now: new Date(Date.UTC(2026, 11, 19, 14, 0, 0)), remote: remote() });
    assert.match(text, /Remote read-back/);
    assert.match(text, /remote UI copy/);
    assert.match(text, /3 match · 1 differ/);
    assert.match(text, /3\.81 V/);
    assert.match(text, /2026-12-19T13:36:52Z/);
    assert.match(text, /trusted network/);
    for (const secret of ["RAW-ETAG-SECRET", "SERIAL-SECRET", "02:00:5e:00:00:01"]) {
      assert.ok(!text.includes(secret), `${secret} reached the report`);
    }
  });

  it("shows skipped, timed-out and failed values as unknown, never as healthy", () => {
    const value = remote();
    value.health.batteryVoltage = reading(null, "skipped", null, null);
    value.health.temperature = reading(null, "timeout", null);
    value.health.backlightMax = reading(null, "error", 500);
    value.exposure = { reading: reading(null, "error", 500), status: "unknown", warning: null, services: [] };
    assert.equal(row(value, "Health", "Battery voltage").value, "Not read");
    assert.equal(row(value, "Health", "Temperature").value, "Unknown (timed out)");
    assert.match(row(value, "Health", "Backlight actual / maximum").value, /maximum Unknown \(read failed \(code 500\)\)/);
    assert.equal(section(value, "USB-Ethernet exposure").notices.length, 0);
    const { text } = buildDiagnosticsReport(diagSnapshot(), { remote: value });
    assert.match(text, /Unknown \(timed out\)/);
    assert.match(text, /Unknown \(read failed \(code 500\)\)/);
  });
});
