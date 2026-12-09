/*
 * #248: hold on a digit button (ordinary on-screen button or Smart Control /
 * Companion hard number key) can start an activity or run a sequence.
 */

import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  addButton,
  buildTouchControlsMapList,
  keyRowsChanged,
  readActivitySequences,
  readHardKeys,
  readTouchScreen,
  sameKey,
  setPressMode,
} from "../public/js/views/touch-model.js";
import { validateMapList } from "../public/js/views/remote-model.js";

const NOW = 1_750_000_000_000;

function makeFixture() {
  const raw = JSON.parse(readFileSync(new URL("../fixtures/activity-config.json", import.meta.url), "utf8"));
  const ids = new Set(raw.activityList.Activities.map((a) => String(a["Id-"])));
  raw.mapList.ButtonMaps = raw.mapList.ButtonMaps.filter((m) => m["ActivityId-"] == null || ids.has(String(m["ActivityId-"])));
  raw.functionList = {
    FunctionMaps: [...ids].map((id) => ({ __type: "ActivityFunctionMap", "ActivityId-": Number(id), FunctionGroups: [] })),
  };
  return raw;
}

function findActivityIds(cfg) {
  const mapOf = (id) => cfg.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === id);
  const acts = cfg.activityList.Activities.map((a) => String(a["Id-"]));
  const srcId = acts.find((id) => mapOf(`16417Activity${id}`) && mapOf(`16414Activity${id}`));
  const targetId = acts.find((id) => id !== srcId);
  const devId = String(cfg.deviceList.DevicesWithFeatures[0].Device["Id-"]);
  return { srcId, targetId, devId };
}

function withSequence(cfg, mapId, seqId, name, devId) {
  const clone = structuredClone(cfg);
  const map = clone.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === mapId);
  map.Sequences = [
    ...(map.Sequences ?? []),
    {
      SequenceId: seqId,
      Name: name,
      Actions: [
        { __type: "ButtonCommandAction", "DeviceId-": Number(devId), CommandName: "PowerOn", Order: 1, EventType: 0, Id: 0 },
      ],
    },
  ];
  return clone;
}

function devicesNamedBy(graph) {
  const ids = new Set();
  JSON.stringify(graph, (key, value) => {
    if (key === "DeviceId-" && value != null) ids.add(Number(value));
    return value;
  });
  return { DevicesWithFeatures: [...ids].map((id) => ({ Device: { "Id-": id } })) };
}

function withCompanionMap(cfg, srcId, devId) {
  const clone = withSequence(cfg, `16417Activity${srcId}`, 501, "TurnOnAmp", devId);
  const smart = clone.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${srcId}`);
  clone.mapList.ButtonMaps.push({
    ...structuredClone(smart),
    "ButtonMapId-": 9999001,
    ButtonMapIdentifier: `16422Activity${srcId}`,
    Sequences: [],
  });
  return clone;
}

describe("FR #248: digit button activity & sequence hold actions", () => {
  it("writes and round-trips ButtonActivityAction and ButtonSequenceAction on ordinary on-screen digit buttons", () => {
    const baseCfg = makeFixture();
    const { srcId, targetId, devId } = findActivityIds(baseCfg);
    const cfg = withSequence(baseCfg, `16417Activity${srcId}`, 501, "TurnOnAmp", devId);

    const beforeTouch = cfg.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${srcId}`);
    const beforePad = beforeTouch.Buttons.filter((b) => b.__type === "SoftRemoteButton" && b.FunctionGroupType === 2);

    let draft = readTouchScreen(cfg, srcId);
    draft = addButton(draft, {
      label: "1",
      deviceId: devId,
      command: "1",
      functionId: 0,
      pressMode: "custom",
      longPress: { kind: "activity", activityId: targetId },
    });
    draft = addButton(draft, {
      label: "2",
      deviceId: devId,
      command: "2",
      functionId: 0,
      pressMode: "custom",
      longPress: { kind: "sequence", sequenceId: "501", name: "TurnOnAmp" },
    });

    const mapList = buildTouchControlsMapList(cfg, { soft: draft }, { now: NOW });
    assert.deepEqual(validateMapList(mapList, cfg), []);

    const touchMap = mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${srcId}`);
    const btn1 = touchMap.Buttons.find((b) => b.TextOnRemote === "1" && b.FunctionGroupType === 0);
    const btn2 = touchMap.Buttons.find((b) => b.TextOnRemote === "2" && b.FunctionGroupType === 0);
    assert.equal(btn1.ButtonAction.CommandName, "1");
    assert.equal(btn1.ButtonAction.EventType, 0);
    assert.deepEqual(btn1.ButtonLongPressAction, {
      __type: "ButtonActivityAction",
      "ActivityId-": Number(targetId),
      Order: 0,
      EventType: 2,
      Id: 0,
    });
    assert.equal(btn2.ButtonAction.CommandName, "2");
    assert.equal(btn2.ButtonAction.EventType, 0);
    assert.deepEqual(btn2.ButtonLongPressAction, {
      __type: "ButtonSequenceAction",
      SequenceId: 501,
      Order: 0,
      EventType: 2,
      Id: 0,
    });

    // FGT2 number pad buttons stay untouched.
    const afterPad = touchMap.Buttons.filter((b) => b.__type === "SoftRemoteButton" && b.FunctionGroupType === 2);
    assert.deepEqual(afterPad, beforePad);

    // Round-trip via readTouchScreen and update hold mode via setPressMode.
    const reread = readTouchScreen({ ...cfg, mapList }, srcId);
    const r1 = reread.rows.find((r) => r.label === "1");
    const r2 = reread.rows.find((r) => r.label === "2");
    assert.equal(r1.pressMode, "custom");
    assert.deepEqual(r1.longPress, { kind: "activity", activityId: targetId });
    assert.equal(r2.pressMode, "custom");
    assert.deepEqual(r2.longPress, { kind: "sequence", sequenceId: "501", name: "TurnOnAmp" });

    const switched = setPressMode(reread, r1.key, "custom", { kind: "sequence", sequenceId: "501", name: "TurnOnAmp" });
    assert.deepEqual(switched.rows.find((r) => r.key === r1.key).longPress, {
      kind: "sequence",
      sequenceId: "501",
      name: "TurnOnAmp",
    });
  });

  it("writes and round-trips activity and sequence holds on Smart Control (16414) and Companion (16422) number hard keys", () => {
    const baseCfg = makeFixture();
    const { srcId, targetId, devId } = findActivityIds(baseCfg);
    const cfg = withCompanionMap(baseCfg, srcId, devId);

    // Sequence in 16417Activity is surfaced to 16414 / 16422 hard-key editor.
    assert.equal(readActivitySequences(cfg, srcId, { remote: "16414" }).some((s) => s.sequenceId === "501"), true);

    const makeRows = (remote) => {
      const read = readHardKeys(cfg, srcId, { remote });
      const rows = read.rows.filter((r) => r.buttonKey !== "Number1" && r.buttonKey !== "Number2");
      rows.push({
        key: "Number1",
        buttonKey: "Number1",
        buttonId: null,
        action: { kind: "command", deviceId: devId, command: "1", functionId: 0 },
        pressMode: "custom",
        longPress: { kind: "activity", activityId: targetId },
        doublePress: null,
        extra: false,
        locked: false,
      });
      rows.push({
        key: "Number2",
        buttonKey: "Number2",
        buttonId: null,
        action: { kind: "command", deviceId: devId, command: "2", functionId: 0 },
        pressMode: "custom",
        longPress: { kind: "sequence", sequenceId: "501", name: "TurnOnAmp" },
        doublePress: null,
        extra: false,
        locked: false,
      });
      return { read, rows };
    };

    const smart = makeRows("16414");
    const companion = makeRows("16422");
    const mapList = buildTouchControlsMapList(cfg, {
      hard: { activityId: srcId, rows: smart.rows, base: smart.read.base },
      twins: [{ remote: "16422", rows: companion.rows, base: companion.read.base }],
    }, { now: NOW, remote: "16414" });

    assert.deepEqual(validateMapList(mapList, cfg), []);

    const smartMap = mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${srcId}`);
    const compMap = mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16422Activity${srcId}`);
    for (const [label, map] of [["16414", smartMap], ["16422", compMap]]) {
      const n1 = map.Buttons.find((b) => b.__type === "HardRemoteButton" && b.ButtonKey === "Number1");
      const n2 = map.Buttons.find((b) => b.__type === "HardRemoteButton" && b.ButtonKey === "Number2");
      assert.equal(n1.FunctionGroupType, 2, label);
      assert.equal(n1.ButtonAction.CommandName, "1", label);
      assert.equal(n1.ButtonAction.EventType, 1, label);
      assert.deepEqual(n1.ButtonLongPressAction, {
        __type: "ButtonActivityAction",
        "ActivityId-": Number(targetId),
        Order: 0,
        EventType: 2,
        Id: 0,
      }, label);

      assert.equal(n2.FunctionGroupType, 2, label);
      assert.equal(n2.ButtonAction.CommandName, "2", label);
      assert.equal(n2.ButtonLongPressAction.__type, "ButtonSequenceAction", label);
      assert.equal(n2.ButtonLongPressAction.EventType, 2, label);
      assert.ok(map.Sequences.some((s) => s.SequenceId === n2.ButtonLongPressAction.SequenceId && s.Name === "TurnOnAmp"), label);
    }

    // Copied sequence IDs stay distinct across maps.
    const smartSeqId = smartMap.Buttons.find((b) => b.ButtonKey === "Number2").ButtonLongPressAction.SequenceId;
    const compSeqId = compMap.Buttons.find((b) => b.ButtonKey === "Number2").ButtonLongPressAction.SequenceId;
    assert.notEqual(smartSeqId, compSeqId);

    // Round-trip & sameKey / keyRowsChanged.
    const after = { ...cfg, mapList };
    const smartBack = readHardKeys(after, srcId, { remote: "16414" });
    const compBack = readHardKeys(after, srcId, { remote: "16422" });
    const s1 = smartBack.rows.find((r) => r.buttonKey === "Number1");
    const s2 = smartBack.rows.find((r) => r.buttonKey === "Number2");
    const c2 = compBack.rows.find((r) => r.buttonKey === "Number2");
    assert.equal(s1.pressMode, "custom");
    assert.deepEqual(s1.longPress, { kind: "activity", activityId: targetId });
    assert.equal(s2.pressMode, "custom");
    assert.equal(s2.longPress.kind, "sequence");
    assert.equal(s2.longPress.name, "TurnOnAmp");
    assert.equal(sameKey(s2, c2), true);
    assert.equal(sameKey(s1, s2), false);
    assert.equal(keyRowsChanged(smart.read.rows, smartBack.rows), true);
  });

  it("passes codexactivity.lua validateGraph (LuaJIT) for activity and sequence holds on soft and hard digit keys", (t) => {
    const probe = spawnSync("luajit", ["-v"], { encoding: "utf8" });
    if (probe.error || probe.status !== 0) {
      t.skip("luajit is not available");
      return;
    }
    const baseCfg = makeFixture();
    const { srcId, targetId, devId } = findActivityIds(baseCfg);
    const cfg = withCompanionMap(baseCfg, srcId, devId);

    let soft = readTouchScreen(cfg, srcId);
    soft = addButton(soft, {
      label: "1",
      deviceId: devId,
      command: "1",
      functionId: 0,
      pressMode: "custom",
      longPress: { kind: "activity", activityId: targetId },
    });
    soft = addButton(soft, {
      label: "2",
      deviceId: devId,
      command: "2",
      functionId: 0,
      pressMode: "custom",
      longPress: { kind: "sequence", sequenceId: "501", name: "TurnOnAmp" },
    });

    const smartRead = readHardKeys(cfg, srcId, { remote: "16414" });
    const smartRows = [
      ...smartRead.rows.filter((r) => r.buttonKey !== "Number1" && r.buttonKey !== "Number2"),
      {
        key: "Number1",
        buttonKey: "Number1",
        buttonId: null,
        action: { kind: "command", deviceId: devId, command: "1", functionId: 0 },
        pressMode: "custom",
        longPress: { kind: "activity", activityId: targetId },
        doublePress: null,
      },
      {
        key: "Number2",
        buttonKey: "Number2",
        buttonId: null,
        action: { kind: "command", deviceId: devId, command: "2", functionId: 0 },
        pressMode: "custom",
        longPress: { kind: "sequence", sequenceId: "501", name: "TurnOnAmp" },
        doublePress: null,
      },
    ];

    const mapList = buildTouchControlsMapList(cfg, {
      soft,
      hard: { rows: smartRead.rows },
      twins: [{ remote: "16414", rows: smartRows, base: smartRead.base }],
    }, { now: NOW });

    const dir = mkdtempSync(join(tmpdir(), "fr248-validate-"));
    try {
      const file = join(dir, "cases.json");
      const filteredMapList = { ButtonMaps: mapList.ButtonMaps.filter((m) => m["ActivityId-"] != null) };
      writeFileSync(file, JSON.stringify({
        cases: [{
          name: "fr248-soft-and-hard-digit-holds",
          expect: "valid",
          stock: "ok",
          graph: {
            activityList: cfg.activityList,
            mapList: filteredMapList,
            functionList: cfg.functionList,
            deviceList: devicesNamedBy({ activityList: cfg.activityList, mapList: filteredMapList }),
          },
        }],
      }));
      const out = execFileSync("luajit", ["tools/touch-validator/codexactivity-validate-test.lua", file], {
        cwd: new URL("../../../", import.meta.url).pathname,
        encoding: "utf8",
      });
      assert.match(out, /1\/1 cases passed/);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });

  it("exposes Start an activity, Run a sequence, and the plain number-pad note in UI and docs", () => {
    const view = readFileSync(new URL("../public/js/views/touch-screen.js", import.meta.url), "utf8");
    const touchDoc = readFileSync(new URL("../../../docs/TOUCH_EDITOR.md", import.meta.url), "utf8");
    const guideDoc = readFileSync(new URL("../../../docs/ACTIVITIES_GUIDE.md", import.meta.url), "utf8");
    const padNote = "The number pad can't do a long press. Add an on-screen button with the digit instead.";

    assert.match(view, /Start an activity/);
    assert.match(view, /Run a sequence/);
    assert.match(view, /data-long-activity/);
    assert.match(view, /data-long-sequence/);
    assert.match(view, /data-h-long-activity/);
    assert.match(view, /data-h-long-sequence/);
    assert.ok(view.includes(padNote));
    assert.ok(touchDoc.includes(padNote));
    assert.ok(guideDoc.includes(padNote));
  });
});
