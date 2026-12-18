/* The advanced editor's contract with the hub (review M2). Every `return nil`
   in validateGraph() (payload/activity/codexactivity.lua) and every refusal
   in commitActivityResources() must have
   - a line in LUA_CONTRACT / COMMIT_ONLY (advanced-editor-rules.js): checked
     statically against the Lua source below, so a new hub rule fails here;
   - a negative case that the real Lua rejects with that line's words, run
     under luajit through tools/touch-validator/codexactivity-contract-run.lua
     (the harness of codexactivity-validate-test.lua, 5th argument included);
   - for validateGraph rules, the editor's rule of the same id must catch the
     same case, so Save says so before the 20-second hub round trip.
   Checks the hub makes in C before the Lua (routes_activities.c:633
   validate_resource_json, the 1 MiB body cap) and the stock reader's rules
   (#86, #114, #193) are listed in docs/ADVANCED_EDITOR_REBUILD.md §8.3. */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { COMMIT_ONLY, LUA_CONTRACT, checkGraph } from "../public/js/views/advanced-editor-rules.js";

const ROOT = new URL("../../../", import.meta.url).pathname;
const LUA = readFileSync(join(ROOT, "payload/activity/codexactivity.lua"), "utf8").split("\n");

function luaBody(name, prefix = `local function ${name}(`) {
  const start = LUA.findIndex((l) => l.startsWith(prefix));
  const end = LUA.findIndex((l, i) => i > start && l === "end");
  assert.ok(start >= 0 && end > start, `${name} is in codexactivity.lua`);
  return LUA.slice(start, end + 1).map((text, i) => ({ text, line: start + i + 1 }));
}

function validateGraphContractBody() {
  const graphBody = luaBody("validateGraph");
  const buttonBody = luaBody("configReady.validateButtonMap", "function configReady.validateButtonMap(");
  const callIdx = graphBody.findIndex((l) => l.text.includes("configReady.validateButtonMap("));
  assert.ok(callIdx >= 0, "validateGraph delegates button map checks to configReady.validateButtonMap");
  return [...graphBody.slice(0, callIdx), ...buttonBody, ...graphBody.slice(callIdx + 1)];
}

/* A `return nil, …` line, with the continuation lines that finish its message. */
function refusals(body, pattern) {
  const out = [];
  body.forEach(({ text, line }, i) => {
    if (!pattern.test(text)) return;
    let words = text;
    for (let j = i + 1; /\.\.\s*$/.test(words) && j < body.length; j += 1) words += ` ${body[j].text.trim()}`;
    out.push({ line, words });
  });
  return out;
}

/* -- a valid graph and one mutation per hub rule --------------------------------- */

const NULL = null;
function graph() {
  const act = (id, name) => ({ "Id-": id, Name: name, ActivityOrder: id - 301, Type: 1, ActivityGroup: 1,
    Roles: [{ __type: "DisplayActivityRole", "DeviceId-": 10, "Id-": 9100 + id, PowerOnOrder: 0, PowerOffOrder: 0, SelectedInput: NULL, NextDevicePowerOnDelay: NULL }] });
  const hard = (id, key) => ({ __type: "HardRemoteButton", ButtonId: id, ButtonKey: key, ButtonState: 1, FunctionGroupType: 0,
    ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: key, "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 },
    ButtonLongPressAction: NULL, ButtonDoublePressAction: NULL });
  const map = (activity, mapId, buttons) => ({ __type: "ActivityButtonMap", "ButtonMapId-": mapId, "ActivityId-": activity,
    ButtonMapIdentifier: `16414Activity${activity}`, "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001, Sequences: [], Buttons: buttons });
  return {
    activityList: { Activities: [act(301, "Watch TV"), act(302, "Music")] },
    mapList: { ButtonMaps: [
      map(301, 5301, [hard(2001, "VolumeUp"), hard(2002, "Mute")]),
      map(302, 5302, [hard(2101, "VolumeUp")]),
      { __type: "RootButtonMap", ButtonMapIdentifier: "16414Root", "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001, Buttons: [] },
    ] },
    functionList: { FunctionMaps: [
      { __type: "ActivityFunctionMap", "ActivityId-": 301, UIModeName: "Functions.UserConfigurator.301", FunctionGroups: [] },
      { __type: "ActivityFunctionMap", "ActivityId-": 302, UIModeName: "Functions.UserConfigurator.302", FunctionGroups: [] },
      { __type: "DeviceFunctionMap", "DeviceId-": 10, FunctionGroups: [{ Name: "Volume", Functions: [{ "DeviceId-": 10, Name: "VolumeUp" }] }] },
    ] },
    deviceList: { DevicesWithFeatures: [{ Device: { "Id-": 10, Name: "Receiver", Transport: 1 }, Commands: [] }] },
  };
}

const map1 = (g) => g.mapList.ButtonMaps[0];
const btn1 = (g) => map1(g).Buttons[0];
const soft = (id, slot) => ({ __type: "SoftRemoteButton", ButtonId: id, ButtonState: 1, FunctionGroupType: 0, TextOnRemote: `S${id}`,
  MenuItem: { IndexInMenu: slot, MenuName: "Activity.301" },
  ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "Info", "FunctionId-": 0, Order: 0, EventType: 0, Id: 0 } });
const withSequence = (g, actions) => { map1(g).Sequences = [{ SequenceId: 77, Name: "Seq", Actions: actions }]; };

/* [LUA_CONTRACT key, rule id, mutate(graph)] — one case per `return nil`. */
const CASES = [
  ["ActivityList.Activities must be an array", "shape", (g) => { g.activityList = { Activities: "x" }; }],
  ["MapList.ButtonMaps must be an array", "shape", (g) => { g.mapList = {}; }],
  ["FunctionList.FunctionMaps must be an array", "shape", (g) => { g.functionList = { FunctionMaps: 4 }; }],
  ["DeviceList.DevicesWithFeatures must be an array", "shape", (g) => { g.deviceList = {}; }],
  ["ActivityList contains a non-object activity", "activity-shape", (g) => { g.activityList.Activities.push("x"); }],
  ["ActivityList contains an invalid activity ID", "activity-id", (g) => { g.activityList.Activities[0]["Id-"] = -1; }],
  ["ActivityList contains duplicate activity ID", "activity-id", (g) => { g.activityList.Activities[1]["Id-"] = 301; }],
  ["has an invalid Roles value", "activity-shape", (g) => { g.activityList.Activities[0].Roles = "x"; }],
  ["roleError", "missing-device", (g) => { g.activityList.Activities[0].Roles[0]["DeviceId-"] = 99; }],
  ["MapList contains a non-object button map", "map-shape", (g) => { g.mapList.ButtonMaps.push(5); }],
  ["mapError", "orphan-map", (g) => { map1(g)["ActivityId-"] = 999; }],
  ["mapDeviceError", "missing-device", (g) => { g.mapList.ButtonMaps.push({ __type: "DeviceButtonMap", "DeviceId-": 99, Buttons: [] }); }],
  ["\" has an unknown or missing __type", "map-shape", (g) => { map1(g).__type = "OddMap"; }],
  ["is missing its Buttons array", "map-shape", (g) => { delete map1(g).Buttons; }],
  ["has an invalid Sequences value", "sequence-shape", (g) => { map1(g).Sequences = 3; }],
  ["has a sequence without a SequenceId", "sequence-shape", (g) => { map1(g).Sequences = [{ Actions: [] }]; }],
  ["is missing its Actions array", "sequence-shape", (g) => { map1(g).Sequences = [{ SequenceId: 77 }]; }],
  ["has a step with an unknown or missing __type", "sequence-shape", (g) => withSequence(g, [{ Duration: 5 }])],
  ["stepDeviceError", "missing-device", (g) => withSequence(g, [{ __type: "ButtonCommandAction", "DeviceId-": 99, CommandName: "x" }])],
  ["has a delay step without a numeric Duration", "sequence-shape", (g) => withSequence(g, [{ __type: "ButtonDelayAction", Duration: "5" }])],
  ["has a step with an unknown or missing __type", "sequence-shape", (g) => withSequence(g, [{ __type: "ButtonOddAction" }])],
  ["contains a non-object button", "button-shape", (g) => { map1(g).Buttons.push(7); }],
  ["has a button with an unknown or missing __type", "button-shape", (g) => { btn1(g).__type = "Knob"; }],
  ["button is missing ButtonKey", "button-shape", (g) => { btn1(g).ButtonKey = ""; }],
  ["soft button has an invalid MenuItem.IndexInMenu", "button-shape", (g) => { map1(g).Buttons.push({ ...soft(2050, 1), MenuItem: { IndexInMenu: -1 } }); }],
  ["has duplicate IndexInMenu", "menu-slot", (g) => { map1(g).Buttons.push(soft(2050, 4), soft(2051, 4)); }],
  ["actionDeviceError", "missing-device", (g) => { btn1(g).ButtonAction["DeviceId-"] = 99; }],
  ["actionActivityError", "stale-shortcut", (g) => { btn1(g).ButtonLongPressAction = { __type: "ButtonActivityAction", "ActivityId-": 999 }; }],
  ["button references missing sequence", "missing-sequence", (g) => { btn1(g).ButtonAction = { __type: "ButtonSequenceAction", SequenceId: 55, EventType: 1 }; }],
  ["FunctionList contains a non-object function map", "function-shape", (g) => { g.functionList.FunctionMaps.push(1); }],
  ["FunctionList references missing activity", "orphan-map", (g) => { g.functionList.FunctionMaps.push({ __type: "ActivityFunctionMap", "ActivityId-": 999, FunctionGroups: [] }); }],
  ["FunctionList contains duplicate activity map", "function-duplicate", (g) => { g.functionList.FunctionMaps.push({ __type: "ActivityFunctionMap", "ActivityId-": 301, FunctionGroups: [] }); }],
  ["functionDeviceError", "missing-device", (g) => { g.functionList.FunctionMaps[2]["DeviceId-"] = 99; }],
  ["FunctionList contains unknown function map type", "function-shape", (g) => { g.functionList.FunctionMaps.push({ __type: "OtherMap", FunctionGroups: [] }); }],
  ["FunctionList contains a map without FunctionGroups", "function-shape", (g) => { delete g.functionList.FunctionMaps[0].FunctionGroups; }],
  ["FunctionList contains an invalid function group", "function-shape", (g) => { g.functionList.FunctionMaps[0].FunctionGroups = [{ Name: "x" }]; }],
  ["functionError", "missing-device", (g) => { g.functionList.FunctionMaps[2].FunctionGroups[0].Functions[0]["DeviceId-"] = 99; }],
  ["FunctionList is missing activity map", "function-missing", (g) => { g.functionList.FunctionMaps.splice(1, 1); }],
];

/* The words the Lua answers each case with (its literal text, or for a
   delegated error the shared helper's). */
const ANSWER = {
  roleError: "role references missing device 99",
  mapError: "MapList references missing activity 999",
  mapDeviceError: "MapList device map references missing device 99",
  stepDeviceError: "sequence 77 step references missing device 99",
  actionDeviceError: "MapList ButtonAction references missing device 99",
  actionActivityError: "MapList ButtonLongPressAction references missing activity 999",
  functionDeviceError: "FunctionList device map references missing device 99",
  functionError: "FunctionList action references missing device 99",
  "\" has an unknown or missing __type": "has an unknown or missing __type",
};

const COMMIT_CASES = [
  ["configReady.blockerOff", { blocker: false }, "The cloud blocker is off, so nothing was changed."],
  ["activity resources changed since this editor loaded", { baseRevision: "stale", files: true }],
  ["activityReadError", { current: {} }, "could not read local ActivityList"],
  ["mapReadError", { current: { ActivityList: true } }, "could not read local MapList"],
  ["functionReadError", { current: { ActivityList: true, MapList: true } }, "could not read local FunctionList"],
  ["deviceReadError", { current: { ActivityList: true, MapList: true, FunctionList: true } }, "could not read local DeviceList"],
  ["validationError", { all: true, mutate: (g) => { g.activityList.Activities[1]["Id-"] = 301; } }, "duplicate activity ID 301"],
  ["a Harmony sync is in progress", { all: true }],
];

function runLua(cases) {
  const dir = mkdtempSync(join(tmpdir(), "ae-contract-"));
  try {
    const file = join(dir, "cases.json");
    writeFileSync(file, JSON.stringify(cases));
    const out = execFileSync("luajit", ["-joff", join(ROOT, "tools/touch-validator/codexactivity-contract-run.lua"), file], { encoding: "utf8" });
    return new Map(out.trim().split("\n").map((l) => {
      const [name, ok, err] = l.split("\t");
      return [name, { ok, err }];
    }));
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

describe("advanced editor ↔ hub contract (validateGraph)", () => {
  const body = validateGraphContractBody();
  const lines = refusals(body, /return nil/);

  it("lists every `return nil` in validateGraph", () => {
    assert.ok(lines.length >= 38, `found ${lines.length}`);
    assert.equal(LUA_CONTRACT.length, lines.length, "one LUA_CONTRACT entry per `return nil`");
    // Entry i names line i: a new, moved or reworded hub rule fails here.
    const wrong = lines.filter(({ words }, i) => !words.includes(LUA_CONTRACT[i][0]));
    assert.deepEqual(wrong.map((l) => `${l.line}: ${l.words.trim()}`), []);
  });

  it("has one negative case per entry, each using the entry's rule", () => {
    assert.deepEqual(CASES.map((c) => c[0]), LUA_CONTRACT.map((c) => c[0]));
    for (const [key, rule] of CASES) assert.equal(rule, LUA_CONTRACT.find((c) => c[0] === key)[1], key);
  });

  it("the valid graph passes both the Lua and the editor", () => {
    const g = graph();
    const out = runLua([{ name: "valid", graph: g }]);
    assert.equal(out.get("valid").ok, "ok", out.get("valid").err);
    assert.deepEqual(checkGraph(g).filter((i) => i.hub), []);
  });

  it("every case is refused by the Lua with its own words, and caught by the editor's rule first", () => {
    const cases = CASES.map(([key, , mutate], i) => {
      const g = graph();
      mutate(g);
      return { name: `${i}:${key}`, graph: g };
    });
    const out = runLua(cases);
    CASES.forEach(([key, rule], i) => {
      const got = out.get(`${i}:${key}`);
      const words = ANSWER[key] ?? key;
      assert.equal(got?.ok, "nil", `${key}: the Lua accepted it`);
      assert.ok(got.err.includes(words), `${key}: Lua said “${got.err}”`);
      const rules = checkGraph(cases[i].graph, { activityId: "301" }).filter((x) => x.hub).map((x) => x.rule);
      assert.ok(rules.includes(rule), `${key}: editor found ${rules.join(", ") || "nothing"}, expected ${rule}`);
    });
  });

  it("passes the 5th argument: a duplicate slot already in the saved map is allowed (#178)", () => {
    const old = graph();
    map1(old).Buttons.push(soft(2050, 4), soft(2051, 4));
    const edited = structuredClone(old);
    btn1(edited).ButtonAction.CommandName = "VolumeDown";
    const out = runLua([{ name: "baseline", graph: edited, oldMapList: old.mapList }, { name: "strict", graph: edited }]);
    assert.equal(out.get("baseline").ok, "ok", out.get("baseline").err);
    assert.equal(out.get("strict").ok, "nil");
    assert.deepEqual(checkGraph(edited, { oldMapList: old.mapList }).filter((i) => i.rule === "menu-slot"), []);
    assert.equal(checkGraph(edited).filter((i) => i.rule === "menu-slot").length, 1);
  });

  it("real Logitech 16422Root MusicActivity (ButtonId 0, ButtonState 0) passes validateGraph (with 5th arg) and editor checkGraph", () => {
    const g = graph();
    g.mapList.ButtonMaps.push({
      __type: "RootButtonMap",
      "ButtonMapId-": 16925349,
      "RemoteId-": 7087580,
      "SurfaceId-": 6593520,
      "ButtonMapSurfaceId-": 6593520,
      ButtonMapIdentifier: "16422Root",
      DateModified: "/Date(1793666242911+0000)/",
      Sequences: null,
      Buttons: [
        {
          __type: "HardRemoteButton",
          ButtonId: 1305699933,
          ButtonKey: "WatchTVActivity",
          ButtonState: 1,
          FunctionGroupType: 0,
          ButtonAction: { __type: "ButtonActivityAction", "ActivityId-": 301, Order: 0, EventType: 1, Id: 0 },
          ButtonLongPressAction: null,
          ButtonDoublePressAction: null,
        },
        {
          __type: "HardRemoteButton",
          ButtonId: 0,
          ButtonKey: "MusicActivity",
          ButtonState: 0,
          FunctionGroupType: 0,
          ButtonAction: { __type: "ButtonActivityAction", "ActivityId-": 302, Order: 0, EventType: 1, Id: 0 },
          ButtonLongPressAction: null,
          ButtonDoublePressAction: null,
        },
      ],
    });
    const out = runLua([{ name: "root-button0", graph: g, oldMapList: g.mapList }]);
    assert.equal(out.get("root-button0").ok, "ok", out.get("root-button0").err);
    assert.deepEqual(checkGraph(g, { activityId: "301", oldMapList: g.mapList }).filter((i) => i.hub), []);
  });
});

describe("advanced editor ↔ hub contract (commitActivityResources)", () => {
  const body = luaBody("commitActivityResources");
  const lines = refusals(body, /ok = false/);

  it("lists every refusal before the commit", () => {
    // Refusals up to the sync guard; after it the commit runs and answers
    // with resourcemanager's own error (rolled back), which the C side turns
    // into a 500 (classifyError: "error", or "busy" while reloading).
    const guard = body.findIndex((l) => l.text.includes("isAnySyncInProgress"));
    const before = body.slice(0, guard + 6);
    const texts = before.map((l) => l.text).join("\n");
    const count = (texts.match(/ok = false/g) ?? []).length;
    assert.equal(COMMIT_ONLY.length, count);
    for (const [key] of COMMIT_ONLY) assert.ok(texts.includes(key), key);
    assert.ok(lines.length >= count);
  });

  it("each refusal happens, with its words", () => {
    const base = graph();
    const cases = COMMIT_CASES.map(([key, spec]) => {
      const g = graph();
      spec.mutate?.(g);
      const current = {};
      const lists = { ActivityList: base.activityList, MapList: base.mapList, FunctionList: base.functionList, DeviceList: base.deviceList };
      for (const name of Object.keys(lists)) if (spec.all || spec.current?.[name]) current[name] = lists[name];
      const files = spec.files ? {
        "/data/resources/ActivityList.json": "{}", "/data/resources/MapList.json": "{}", "/data/resources/FunctionList.json": "{}",
      } : null;
      return { name: key, graph: g, commit: { blocker: spec.blocker, current, files, baseRevision: spec.baseRevision ?? null, sync: true } };
    });
    const out = runLua(cases);
    for (const [key, , words] of COMMIT_CASES) {
      const got = out.get(key);
      assert.equal(got?.ok, "nil", key);
      assert.ok(got.err.includes(words ?? key), `${key}: “${got.err}”`);
    }
  });
});
