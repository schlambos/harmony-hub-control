/*
 * #369: a sequence can be a hard key's press action inside an activity, on
 * remotes without a screen (Smart Control 16414, Companion 16422) as well as
 * on screen remotes. Logitech's own maps carry ButtonSequenceAction presses
 * on HardRemoteButtons (EventType 1); the stock engine resolves the sequence
 * in the button's own map and runs it on press.
 */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  buildTouchControlsMapList,
  readHardKeys,
  sameKey,
} from "../public/js/views/touch-model.js";
import { validateMapList } from "../public/js/views/remote-model.js";
import { buildActivityGraph, draftButtonsFromMap } from "../public/js/wizard-model.js";

const NOW = 1_750_000_000_000;
const repoRoot = new URL("../../../", import.meta.url).pathname;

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

function seq(id, name, devId) {
  return {
    SequenceId: id,
    Name: name,
    Actions: [
      { __type: "ButtonCommandAction", "DeviceId-": Number(devId), CommandName: "PowerOn", Order: 1, EventType: 0, Id: 0 },
      { __type: "ButtonDelayAction", Duration: 1, Order: 2 },
    ],
  };
}

/* Sequence 501 lives only in the Touch map, as one created there would. */
function withTouchSequence(cfg, srcId, devId) {
  const clone = structuredClone(cfg);
  const touch = clone.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${srcId}`);
  touch.Sequences = [...(touch.Sequences ?? []), seq(501, "TurnOnAmp", devId)];
  return clone;
}

function hardRow(buttonKey, action, extra = {}) {
  return {
    key: buttonKey,
    buttonKey,
    buttonId: null,
    action,
    pressMode: "standard",
    longPress: null,
    doublePress: null,
    extra: false,
    locked: false,
    ...extra,
  };
}

describe("#369 sequence press on a hard key", () => {
  it("touch writer puts a ButtonSequenceAction press on a Smart Control key and carries the sequence into its map", () => {
    const base = makeFixture();
    const { srcId, devId } = findActivityIds(base);
    const cfg = withTouchSequence(base, srcId, devId);

    const read = readHardKeys(cfg, srcId, { remote: "16414" });
    const rows = read.rows.filter((r) => r.buttonKey !== "Green");
    rows.push(hardRow("Green", { kind: "sequence", sequenceId: "501", name: "TurnOnAmp" }));

    const mapList = buildTouchControlsMapList(cfg, {
      hard: { activityId: srcId, rows, base: read.base },
    }, { now: NOW, remote: "16414" });

    assert.deepEqual(validateMapList(mapList, cfg), []);
    const smart = mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${srcId}`);
    const green = smart.Buttons.find((b) => b.__type === "HardRemoteButton" && b.ButtonKey === "Green");
    assert.equal(green.ButtonAction.__type, "ButtonSequenceAction");
    assert.equal(green.ButtonAction.EventType, 1);
    assert.ok(
      smart.Sequences.some((s) => String(s.SequenceId) === String(green.ButtonAction.SequenceId) && s.Name === "TurnOnAmp"),
      "the sequence is copied into the Smart Control map",
    );

    // Read back: not locked, kind sequence, and a hub-valid map.
    const back = readHardKeys({ ...cfg, mapList }, srcId, { remote: "16414" });
    const row = back.rows.find((r) => r.buttonKey === "Green");
    assert.equal(row.action.kind, "sequence");
    assert.equal(row.action.name, "TurnOnAmp");
    assert.notEqual(row.locked, true);
    assert.equal(row.pressMode, "standard");
  });

  it("a sequence press keeps a distinct hold, and the same key matches across remotes", () => {
    const base = makeFixture();
    const { srcId, targetId, devId } = findActivityIds(base);
    const cfg = withTouchSequence(base, srcId, devId);
    const smart = cfg.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${srcId}`);
    cfg.mapList.ButtonMaps.push({
      ...structuredClone(smart),
      "ButtonMapId-": 9999002,
      ButtonMapIdentifier: `16422Activity${srcId}`,
      Sequences: [],
    });

    const mk = (remote) => {
      const read = readHardKeys(cfg, srcId, { remote });
      const rows = read.rows.filter((r) => r.buttonKey !== "Green");
      rows.push(hardRow("Green", { kind: "sequence", sequenceId: "501", name: "TurnOnAmp" }, {
        pressMode: "custom",
        longPress: { kind: "activity", activityId: targetId },
      }));
      return { read, rows };
    };
    const s = mk("16414");
    const c = mk("16422");
    const mapList = buildTouchControlsMapList(cfg, {
      hard: { activityId: srcId, rows: s.rows, base: s.read.base },
      twins: [{ remote: "16422", rows: c.rows, base: c.read.base }],
    }, { now: NOW, remote: "16414" });

    assert.deepEqual(validateMapList(mapList, cfg), []);
    for (const prefix of ["16414", "16422"]) {
      const map = mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `${prefix}Activity${srcId}`);
      const green = map.Buttons.find((b) => b.ButtonKey === "Green");
      assert.equal(green.ButtonAction.__type, "ButtonSequenceAction", prefix);
      assert.equal(green.ButtonAction.EventType, 1, prefix);
      assert.deepEqual(green.ButtonLongPressAction, {
        __type: "ButtonActivityAction",
        "ActivityId-": Number(targetId),
        Order: 0,
        EventType: 2,
        Id: 0,
      }, prefix);
      assert.ok(map.Sequences.some((x) => String(x.SequenceId) === String(green.ButtonAction.SequenceId)), prefix);
    }
    const after = { ...cfg, mapList };
    const sBack = readHardKeys(after, srcId, { remote: "16414" }).rows.find((r) => r.buttonKey === "Green");
    const cBack = readHardKeys(after, srcId, { remote: "16422" }).rows.find((r) => r.buttonKey === "Green");
    assert.equal(sBack.pressMode, "custom");
    assert.deepEqual(sBack.longPress, { kind: "activity", activityId: targetId });
    assert.equal(sameKey(sBack, cBack), true);
  });

  it("passes the hub validator (codexactivity.lua)", (t) => {
    const probe = spawnSync("luajit", ["-v"], { encoding: "utf8" });
    if (probe.error || probe.status !== 0) { t.skip("luajit is not available"); return; }
    const base = makeFixture();
    const { srcId, devId } = findActivityIds(base);
    const cfg = withTouchSequence(base, srcId, devId);
    const read = readHardKeys(cfg, srcId, { remote: "16414" });
    const rows = read.rows.filter((r) => r.buttonKey !== "Green");
    rows.push(hardRow("Green", { kind: "sequence", sequenceId: "501", name: "TurnOnAmp" }));
    const mapList = buildTouchControlsMapList(cfg, {
      hard: { activityId: srcId, rows, base: read.base },
    }, { now: NOW, remote: "16414" });
    const ids = new Set();
    JSON.stringify({ mapList }, (k, v) => { if (k === "DeviceId-" && v != null) ids.add(Number(v)); return v; });
    const dir = mkdtempSync(join(tmpdir(), "issue369-validate-"));
    try {
      const file = join(dir, "cases.json");
      writeFileSync(file, JSON.stringify({
        cases: [{
          name: "issue369-smart-control-sequence-press",
          expect: "valid",
          stock: "ok",
          graph: {
            activityList: cfg.activityList,
            mapList: { ButtonMaps: mapList.ButtonMaps.filter((m) => m["ActivityId-"] != null) },
            functionList: cfg.functionList,
            deviceList: { DevicesWithFeatures: [...ids].map((id) => ({ Device: { "Id-": id } })) },
          },
        }],
      }));
      const out = execFileSync("luajit", ["tools/touch-validator/codexactivity-validate-test.lua", file], { cwd: repoRoot, encoding: "utf8" });
      assert.match(out, /1\/1 cases passed/);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });

  it("wizard writer puts a sequence press on the Smart Control map and mirrors it with its sequence", () => {
    const base = makeFixture();
    const { srcId, devId } = findActivityIds(base);
    const cfg = withTouchSequence(base, srcId, devId);
    const activity = cfg.activityList.Activities.find((a) => String(a["Id-"]) === srcId);
    const smart = cfg.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${srcId}`);

    const buttons = draftButtonsFromMap(smart);
    buttons.Green = {
      deviceId: "",
      command: null,
      sequence: { sequenceId: "501", name: "TurnOnAmp" },
      hold: null,
      holdSequence: null,
      doublePress: null,
      source: "user",
      extra: false,
    };
    const graph = buildActivityGraph({
      config: cfg,
      editId: srcId,
      draft: { name: activity.Name ?? "Watch TV", type: 1, roles: [], buttons },
    });
    assert.deepEqual(validateMapList(graph.mapList, cfg), []);
    const smartOut = graph.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${srcId}`);
    const green = smartOut.Buttons.find((b) => b.ButtonKey === "Green");
    assert.equal(green.ButtonAction.__type, "ButtonSequenceAction");
    assert.equal(green.ButtonAction.EventType, 1);
    assert.ok(smartOut.Sequences.some((s) => String(s.SequenceId) === String(green.ButtonAction.SequenceId) && s.Name === "TurnOnAmp"));

    // The Touch mirror carries the press with a resolved sequence of its own.
    const touchOut = graph.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${srcId}`);
    if (touchOut) {
      const tGreen = touchOut.Buttons.find((b) => b.ButtonKey === "Green");
      assert.equal(tGreen?.ButtonAction?.__type, "ButtonSequenceAction");
      assert.ok(touchOut.Sequences.some((s) => String(s.SequenceId) === String(tGreen.ButtonAction.SequenceId)));
    }

    // draftButtonsFromMap reads a sequence press back (not dropped).
    const back = draftButtonsFromMap(smartOut);
    assert.equal(back.Green.sequence?.name, "TurnOnAmp");
  });
});
