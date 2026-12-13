// #201: the old Advanced Editor's load-time repair built a missing 16414
// (Smart Control) activity map and routed the Touch map's colour-key presses
// into it, sequence presses included, without the sequences. The Hub resolves
// a ButtonSequenceAction against its own map only, so it refused the save:
// "MapList map 16414Activity52529231 button references missing sequence 1925596".
// The new editor (js/views/advanced-editor-*.js) repairs nothing on open; the
// "surfaces" fix makes the missing map empty, and a sequence press assigned or
// repaired there brings its sequence along.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { validateMapList } from "../public/js/views/remote-model.js";
import { repairGraph } from "../../activity_graph_repair.mjs";
import { applyFixes, checkGraph, planFixes } from "../public/js/views/advanced-editor-rules.js";
import { createAllocator } from "../public/js/wizard-model.js";
import { setAction } from "../public/js/views/advanced-editor-model.js";

const repoRoot = new URL("../../../", import.meta.url).pathname;
const fixture = JSON.parse(
  readFileSync(new URL("../fixtures/issue201/activity-config.json", import.meta.url), "utf8"),
);
const ACTIVITY = "52529231";

const mapById = (mapList, id) => mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === id);
const hardKey = (map, key) => map.Buttons.find((b) => b.ButtonKey === key);
const slices = (config, id) => ({ activity: config.activityList.Activities.find((a) => String(a["Id-"]) === id), maps: config.mapList.ButtonMaps.filter((m) => String(m["ActivityId-"]) === id) });

// Every sequence press resolves in its own map, as the stock engine needs.
function danglingSequencePresses(mapList) {
  const out = [];
  for (const map of mapList.ButtonMaps) {
    const own = new Set((map.Sequences ?? []).map((s) => String(s.SequenceId)));
    for (const button of map.Buttons) {
      for (const field of ["ButtonAction", "ButtonLongPressAction", "ButtonDoublePressAction"]) {
        const action = button[field];
        if (action?.__type === "ButtonSequenceAction" && !own.has(String(action.SequenceId))) {
          out.push(`${map.ButtonMapIdentifier} ${button.ButtonKey ?? button.ButtonId} ${action.SequenceId}`);
        }
      }
    }
  }
  return out;
}

function luaValidates(cases) {
  const dir = mkdtempSync(path.join(tmpdir(), "issue201-"));
  try {
    const file = path.join(dir, "cases.json");
    writeFileSync(file, JSON.stringify({ cases }));
    return execFileSync("luajit", ["tools/touch-validator/codexactivity-validate-test.lua", file], { cwd: repoRoot, encoding: "utf8" });
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

const graph = (config) => ({ activityList: config.activityList, mapList: config.mapList, functionList: config.functionList, deviceList: config.deviceList });

describe("#201 sequence presses and a missing remote map", () => {
  it("the reporter's hub config is valid as stored, and opening it changes nothing", () => {
    assert.deepEqual(validateMapList(fixture.mapList), []);
    assert.deepEqual(danglingSequencePresses(fixture.mapList), []);
    assert.equal(mapById(fixture.mapList, `16414Activity${ACTIVITY}`), undefined);
    assert.deepEqual(checkGraph(fixture).filter((i) => i.hub), [], "the hub's own rules pass");
  });

  it("the missing Smart Control map blocks Save with a fix; the fix makes it, and the hub accepts the result", (t) => {
    const issues = checkGraph(fixture, { activityId: ACTIVITY });
    assert.ok(issues.some((i) => i.rule === "surface-missing" && i.blocks));
    const plans = planFixes(fixture, issues, ACTIVITY);
    const surfaces = plans.find((p) => p.id === "surfaces");
    assert.deepEqual(surfaces.changes, ["Add an empty map for remote 16414"]);
    const fixed = applyFixes(structuredClone(fixture), plans.map((p) => p.id), ACTIVITY);
    const created = mapById(fixed.mapList, `16414Activity${ACTIVITY}`);
    assert.ok(created);
    assert.deepEqual(created.Buttons, []);
    assert.deepEqual(danglingSequencePresses(fixed.mapList), []);
    assert.deepEqual(checkGraph(fixed, { activityId: ACTIVITY }).filter((i) => i.blocks), []);
    if (spawnSync("luajit", ["-v"]).status !== 0) return t.skip("luajit is not available");
    const out = luaValidates([{ name: "issue201 fixed", expect: "valid", graph: graph(fixed) }]);
    assert.match(out, /PASS issue201 fixed/);
  });

  it("a Touch sequence assigned to a Smart Control key brings the sequence into that map, and the hub accepts it", (t) => {
    const config = applyFixes(structuredClone(fixture), ["surfaces"], ACTIVITY);
    const draft = structuredClone(slices(config, ACTIVITY));
    const touch = draft.maps.find((m) => m.ButtonMapIdentifier === `16417Activity${ACTIVITY}`);
    const smartIndex = draft.maps.findIndex((m) => m.ButtonMapIdentifier === `16414Activity${ACTIVITY}`);
    const green = hardKey(touch, "Green").ButtonAction;
    draft.maps[smartIndex].Buttons.push({ __type: "HardRemoteButton", ButtonId: 1999999001, ButtonKey: "Green", ButtonState: 1, FunctionGroupType: 0, ButtonAction: null, ButtonLongPressAction: null, ButtonDoublePressAction: null });
    assert.equal(setAction(draft, smartIndex, 0, "ButtonAction", { kind: "sequence", sequenceId: green.SequenceId }, createAllocator(config), touch), true);
    const smart = draft.maps[smartIndex];
    const copied = smart.Sequences.find((s) => String(s.SequenceId) === String(green.SequenceId));
    assert.deepEqual(copied, touch.Sequences.find((s) => String(s.SequenceId) === String(green.SequenceId)));
    config.mapList.ButtonMaps = config.mapList.ButtonMaps.filter((m) => String(m["ActivityId-"]) !== ACTIVITY).concat(draft.maps);
    assert.deepEqual(danglingSequencePresses(config.mapList), []);
    if (spawnSync("luajit", ["-v"]).status !== 0) return t.skip("luajit is not available");
    const broken = structuredClone(config);
    mapById(broken.mapList, `16414Activity${ACTIVITY}`).Sequences = [];
    const out = luaValidates([
      { name: "issue201 assigned", expect: "valid", graph: graph(config) },
      { name: "issue201 sequence press without its sequence", expect: "invalid", errorIncludes: `MapList map 16414Activity${ACTIVITY} button references missing sequence`, graph: graph(broken) },
    ]);
    assert.match(out, /2\/2 cases passed/);
  });

  it("tools/activity_graph_repair.mjs routes the same presses with their sequences", () => {
    const { next } = repairGraph(structuredClone(fixture));
    const created = mapById(next.mapList, `16414Activity${ACTIVITY}`);
    assert.ok(created, "the repair tool creates the missing Smart Control map");
    assert.equal(hardKey(created, "Green")?.ButtonAction?.__type, "ButtonSequenceAction");
    assert.deepEqual(danglingSequencePresses(next.mapList), []);
    assert.deepEqual(validateMapList(next.mapList), []);
  });

  it("a press of a sequence nothing holds is cleared by its fix, which names the button and map", () => {
    const config = structuredClone(fixture);
    const touch = mapById(config.mapList, "16417Activity53782167");
    const missingId = hardKey(touch, "Yellow").ButtonAction.SequenceId;
    touch.Sequences = touch.Sequences.filter((s) => String(s.SequenceId) !== String(missingId));
    const issues = checkGraph(config, { activityId: "53782167" }).filter((i) => i.rule === "missing-sequence");
    assert.equal(issues.length, 1);
    const plan = planFixes(config, issues, "53782167").find((p) => p.id === "sequences");
    assert.deepEqual(plan.changes.slice(0, 1), [`Yellow on 16417Activity53782167: clear the press of missing sequence ${missingId}`]);
    applyFixes(config, ["sequences"], "53782167");
    assert.deepEqual(validateMapList(config.mapList), []);
    const after = mapById(config.mapList, "16417Activity53782167");
    assert.equal(hardKey(after, "Info").ButtonAction.__type, "ButtonSequenceAction", "its other presses are untouched");
  });

  it("a press whose sequence a sibling map holds gets a copy instead of being cleared", () => {
    const config = structuredClone(fixture);
    const smart = mapById(config.mapList, "16414Activity53782167");
    const info = hardKey(mapById(config.mapList, "16417Activity53782167"), "Info").ButtonAction;
    hardKey(smart, "Green").ButtonAction = { ...info, Id: 0 };
    assert.ok(validateMapList(config.mapList).length > 0);
    const plan = planFixes(config, checkGraph(config, { activityId: "53782167" }), "53782167").find((p) => p.id === "sequences");
    assert.match(plan.changes[0], /Green on 16414Activity53782167: copy sequence .* from 16417Activity53782167/);
    applyFixes(config, ["sequences"], "53782167");
    assert.deepEqual(validateMapList(config.mapList), []);
    assert.equal(hardKey(smart, "Green").ButtonAction.__type, "ButtonSequenceAction");
  });
});
