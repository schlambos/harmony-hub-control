/*
 * The web sequence step editor: an activity's sequences can be created,
 * edited and deleted on the web as in the Android app. Steps can be added,
 * removed and reordered; a wait steps by half a second; a command can be
 * held (Hold for, #248): Duration in ms, null when off. An edit reaches
 * every copy of the sequence in the activity's maps, because the engine
 * resolves a sequence in the pressed button's own map only.
 */

import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import {
  addSequence,
  applySequenceDraft,
  moveStep,
  parseSequenceSteps,
  removeSequence,
  rowsWithSequenceName,
  rowsWithoutSequence,
  sequenceActionsJson,
  sequenceChoices,
  sequenceProblem,
  sequenceUsage,
  sequencesChanged,
  steppedDelay,
  updateSequence,
} from "../public/js/views/sequence-model.js";
import {
  buildTouchControlsMapList,
  readActivitySequenceDraft,
  readHardKeys,
  readTouchScreen,
} from "../public/js/views/touch-model.js";
import { validateMapList } from "../public/js/views/remote-model.js";
import { HOLD_MAX_MS, holdSupported, steppedHold } from "../public/js/wizard-model.js";

const NOW = 1_750_000_000_000;
const ACTIVITY = "48113644";
const SHIELD = "66690268"; // Bluetooth (transport 32)
const TV = "74521691"; // IR

function fixture() {
  const raw = JSON.parse(readFileSync(new URL("../fixtures/activity-config.json", import.meta.url), "utf8"));
  const ids = new Set(raw.activityList.Activities.map((a) => String(a["Id-"])));
  raw.mapList.ButtonMaps = raw.mapList.ButtonMaps.filter((m) => m["ActivityId-"] == null || ids.has(String(m["ActivityId-"])));
  raw.functionList = {
    FunctionMaps: [...ids].map((id) => ({ __type: "ActivityFunctionMap", "ActivityId-": Number(id), FunctionGroups: [] })),
  };
  return raw;
}

const mapOf = (source, remote, activityId = ACTIVITY) =>
  (source.mapList ?? source).ButtonMaps.find((m) => m.ButtonMapIdentifier === `${remote}Activity${activityId}`);

const command = (deviceId, name, holdMs = null) => ({ kind: "command", deviceId, command: name, functionId: 0, holdMs });
const wait = (seconds) => ({ kind: "delay", seconds });
const plain = (steps) => steps.map(({ raw, ...step }) => step);

/* "Open app" as the app writes it: a held Home, a wait, then Select. */
function storedSequence(id, name = "Open app") {
  return {
    SequenceId: id,
    Name: name,
    Actions: [
      { __type: "ButtonCommandAction", "DeviceId-": Number(SHIELD), CommandName: "Home", "FunctionId-": 0, Order: 0, EventType: 0, Id: 0, Duration: 1500 },
      { __type: "ButtonDelayAction", Duration: 2, Order: 1 },
      { __type: "ButtonCommandAction", "DeviceId-": Number(SHIELD), CommandName: "Select", "FunctionId-": 0, Order: 2, EventType: 0, Id: 0, Duration: null },
    ],
  };
}

/* The sequence in the Touch map as 501 and, as a copy under another id, in the Smart Control's. */
function withSequence() {
  const config = fixture();
  mapOf(config, "16417").Sequences = [storedSequence(501)];
  mapOf(config, "16414").Sequences = [storedSequence(777)];
  return config;
}

function sequenceKey(map, sequenceId, buttonKey, { hold = false } = {}) {
  const action = { __type: "ButtonSequenceAction", SequenceId: sequenceId, Order: 0, EventType: hold ? 2 : 1, Id: 0 };
  const existing = map.Buttons.find((b) => b.__type === "HardRemoteButton" && b.ButtonKey === buttonKey);
  if (hold) existing.ButtonLongPressAction = action;
  else existing.ButtonAction = action;
  return existing;
}

function build(config, draft, extra = {}, options = {}) {
  return buildTouchControlsMapList(config, { soft: readTouchScreen(config, ACTIVITY), sequences: draft, ...extra }, { now: NOW, ...options });
}

describe("sequence steps: Hold for, waits and order", () => {
  it("writes Hold for in milliseconds and null when it is off", () => {
    const json = sequenceActionsJson([command(SHIELD, "Home", 1500), wait(2), command(SHIELD, "Select")]);
    assert.equal(json[0].__type, "ButtonCommandAction");
    assert.equal(json[0].Duration, 1500, "a hold is its length in ms");
    assert.equal(json[2].Duration, null, "no hold is an explicit null");
    assert.ok("Duration" in json[2]);
    assert.deepEqual(json[1], { __type: "ButtonDelayAction", Duration: 2, Order: 1 }, "a wait's Duration is seconds");
    assert.deepEqual(json.map((a) => a.Order), [0, 1, 2]);
    assert.equal(json[0]["DeviceId-"], Number(SHIELD));
    assert.equal(json[0].EventType, 0);
  });

  it("keeps a stored hold, and every other field, on a round trip", () => {
    const stored = storedSequence(501).Actions;
    stored[0].SomethingLogitechWrote = "kept";
    const steps = parseSequenceSteps(stored);
    assert.deepEqual(plain(steps), [command(SHIELD, "Home", 1500), wait(2), command(SHIELD, "Select")]);
    assert.deepEqual(sequenceActionsJson(steps), stored);
    assert.deepEqual(plain(parseSequenceSteps(sequenceActionsJson(steps))), plain(steps));
  });

  it("keeps an off-grid hold as stored and never writes one over the cap", () => {
    const steps = parseSequenceSteps([
      { __type: "ButtonCommandAction", "DeviceId-": 9, CommandName: "1", Order: 0, Duration: 1700 },
      { __type: "ButtonCommandAction", "DeviceId-": 9, CommandName: "2", Order: 1 },
      { __type: "ButtonCommandAction", "DeviceId-": 9, CommandName: "3", Order: 2, Duration: 0 },
    ]);
    assert.deepEqual(steps.map((s) => s.holdMs), [1700, null, null]);
    assert.equal(sequenceActionsJson(steps)[0].Duration, 1700);
    assert.equal(sequenceActionsJson([command("9", "1", 60000)])[0].Duration, HOLD_MAX_MS);
    assert.equal(steppedHold(null, 1), 500, "the stepper starts at half a second");
    assert.equal(steppedHold(5000, 1), 5000, "and stops at five");
    assert.equal(steppedHold(500, -1), null, "below half a second is off");
  });

  it("reads steps in the order the hub runs them", () => {
    const steps = parseSequenceSteps([
      { __type: "ButtonDelayAction", Duration: 1, Order: 2 },
      { __type: "ButtonCommandAction", "DeviceId-": 9, CommandName: "First", Order: 1 },
    ]);
    assert.deepEqual(steps.map((s) => s.kind), ["command", "delay"]);
  });

  it("won't edit a sequence it can't show in full", () => {
    assert.equal(parseSequenceSteps([{ __type: "ButtonChannelAction", Order: 0 }]), null);
    assert.equal(parseSequenceSteps([{ __type: "ButtonCommandAction", Order: 0, CommandName: "NoDevice" }]), null);
    assert.equal(parseSequenceSteps([{ __type: "ButtonCommandAction", "DeviceId-": 9, CommandName: "1", Duration: "long" }]), null);
    assert.equal(parseSequenceSteps([{ __type: "ButtonDelayAction", Duration: "1" }]), null);
    assert.equal(parseSequenceSteps(undefined), null);
  });

  it("moves, removes and adds steps, and steps a wait by half a second from 0.5 to 30", () => {
    const steps = [command(TV, "A"), wait(1), command(TV, "B")];
    assert.deepEqual(moveStep(steps, 2, -1).map((s) => s.command ?? "wait"), ["A", "B", "wait"]);
    assert.deepEqual(moveStep(steps, 0, 1).map((s) => s.command ?? "wait"), ["wait", "A", "B"]);
    assert.equal(moveStep(steps, 0, -1), steps, "the first step can't move up");
    assert.equal(moveStep(steps, 2, 1), steps, "the last step can't move down");
    assert.equal(steppedDelay(1, 1), 1.5);
    assert.equal(steppedDelay(1, -1), 0.5);
    assert.equal(steppedDelay(0.5, -1), 0.5);
    assert.equal(steppedDelay(30, 1), 30);
  });

  it("holds IR and Bluetooth commands only", () => {
    const device = (transport, network) => ({ id: "1", commands: [{ name: "Home", network }], entry: { Device: { Transport: transport } } });
    assert.equal(holdSupported(device(1, false), "Home"), true);
    assert.equal(holdSupported(device(32, false), "Home"), true);
    assert.equal(holdSupported(device(64, true), "Home"), false, "a network command can't be held");
  });

  it("needs a name and at least one command", () => {
    assert.match(sequenceProblem({ name: "  ", steps: [command(TV, "A")] }), /name/);
    assert.match(sequenceProblem({ name: "Night", steps: [wait(1)] }), /command/);
    assert.equal(sequenceProblem({ name: "Night", steps: [command(TV, "A")] }), "");
  });
});

describe("reading an activity's sequences", () => {
  it("lists a sequence once however many maps hold a copy, with every copy's id", () => {
    const draft = readActivitySequenceDraft(withSequence(), ACTIVITY);
    assert.equal(draft.items.length, 1);
    const [item] = draft.items;
    assert.equal(item.key, "501", "the edited remote's own copy names it");
    assert.deepEqual(item.ids, ["501", "777"]);
    assert.equal(item.name, "Open app");
    assert.deepEqual(plain(item.steps), [command(SHIELD, "Home", 1500), wait(2), command(SHIELD, "Select")]);
    assert.equal(sequencesChanged(draft), false);
    const smart = readActivitySequenceDraft(withSequence(), ACTIVITY, { remote: "16414" });
    assert.equal(smart.items[0].key, "777");
  });

  it("offers the draft's sequences, new ones included, to the pickers", () => {
    let draft = readActivitySequenceDraft(withSequence(), ACTIVITY);
    draft = addSequence(draft, { name: "Night", steps: [command(TV, "PowerOff")] });
    assert.deepEqual(sequenceChoices(draft).map((s) => [s.sequenceId, s.name]), [["501", "Open app"], ["new-1", "Night"]]);
    assert.equal(sequencesChanged(draft), true);
  });
});

describe("saving sequences with the rest of the activity's controls", () => {
  it("a save that edits no sequence leaves every sequence byte for byte", () => {
    const config = withSequence();
    const before = JSON.stringify(config.mapList.ButtonMaps.map((m) => m.Sequences ?? null));
    const mapList = build(config, readActivitySequenceDraft(config, ACTIVITY));
    assert.equal(JSON.stringify(mapList.ButtonMaps.map((m) => m.Sequences ?? null)), before);
  });

  it("writes a new sequence into the edited remote's map under an unused id", () => {
    const config = withSequence();
    const draft = addSequence(readActivitySequenceDraft(config, ACTIVITY), {
      name: "  Night   mode ",
      steps: [command(TV, "PowerOff", 2000), wait(1.5), command(SHIELD, "Sleep")],
    });
    const mapList = build(config, draft);
    const touch = mapOf(mapList, "16417");
    assert.equal(touch.Sequences.length, 2);
    const added = touch.Sequences[1];
    assert.equal(added.Name, "Night mode");
    assert.ok(Number.isInteger(added.SequenceId));
    const used = config.mapList.ButtonMaps.flatMap((m) => m.Sequences ?? []).map((s) => s.SequenceId);
    assert.ok(!used.includes(added.SequenceId), "the id is not one a sequence already has");
    assert.deepEqual(added.Actions.map((a) => a.Duration), [2000, 1.5, null]);
    assert.equal(mapOf(mapList, "16414").Sequences.length, 1, "another remote gets a copy only when one of its keys runs it");
    assert.deepEqual(validateMapList(mapList, config), []);
  });

  it("a key on this remote and on another remote can run a sequence created in the same save", () => {
    const config = withSequence();
    const draft = addSequence(readActivitySequenceDraft(config, ACTIVITY), { name: "Night", steps: [command(TV, "PowerOff")] });
    const run = { kind: "sequence", sequenceId: "new-1", name: "Night" };
    const mine = readHardKeys(config, ACTIVITY).rows;
    const theirs = readHardKeys(config, ACTIVITY, { remote: "16414" });
    const row = (rows) => rows.map((r) => (r.buttonKey === "Guide" ? { ...r, action: run, pressMode: "standard", longPress: null } : r));
    assert.ok(mine.some((r) => r.buttonKey === "Guide") && theirs.rows.some((r) => r.buttonKey === "Guide"), "fixture has a Guide key on both");
    const mapList = build(config, draft, {
      hard: { rows: row(mine) },
      twins: [{ remote: "16414", rows: row(theirs.rows), base: theirs.base }],
    });
    for (const remote of ["16417", "16414"]) {
      const map = mapOf(mapList, remote);
      const red = map.Buttons.find((b) => b.__type === "HardRemoteButton" && b.ButtonKey === "Guide");
      assert.equal(red.ButtonAction.__type, "ButtonSequenceAction", remote);
      const sequence = map.Sequences.find((s) => s.SequenceId === red.ButtonAction.SequenceId);
      assert.equal(sequence?.Name, "Night", `${remote} holds the sequence its key runs`);
      assert.equal(sequence.Actions[0].CommandName, "PowerOff");
    }
    assert.deepEqual(validateMapList(mapList, config), []);
  });

  it("an edit replaces every copy and each copy keeps its own id", () => {
    const config = withSequence();
    sequenceKey(mapOf(config, "16414"), 777, "Guide");
    const read = readActivitySequenceDraft(config, ACTIVITY);
    const steps = read.items[0].steps;
    const draft = updateSequence(read, "501", {
      name: "Open Plex",
      steps: [{ ...steps[0], holdMs: null }, steps[2], { ...steps[1], seconds: 3 }, command(TV, "InputHdmi1", 500)],
    });
    assert.equal(sequencesChanged(draft), true);
    const mapList = build(config, draft);
    const touch = mapOf(mapList, "16417").Sequences[0];
    const smart = mapOf(mapList, "16414").Sequences[0];
    assert.equal(touch.SequenceId, 501);
    assert.equal(smart.SequenceId, 777);
    for (const sequence of [touch, smart]) {
      assert.equal(sequence.Name, "Open Plex");
      assert.deepEqual(sequence.Actions.map((a) => a.CommandName ?? "wait"), ["Home", "Select", "wait", "InputHdmi1"]);
      assert.deepEqual(sequence.Actions.map((a) => a.Duration), [null, null, 3, 500]);
      assert.deepEqual(sequence.Actions.map((a) => a.Order), [0, 1, 2, 3]);
    }
    assert.notEqual(touch.Actions, smart.Actions, "the copies don't share one array");
    const red = mapOf(mapList, "16414").Buttons.find((b) => b.ButtonKey === "Guide");
    assert.equal(red.ButtonAction.SequenceId, 777, "the key still runs its map's copy");
    assert.deepEqual(validateMapList(mapList, config), []);
  });

  it("an edit also repairs a copy that kept the same id with older steps", () => {
    const config = withSequence();
    const stale = storedSequence(501, "Open app");
    stale.Actions = stale.Actions.slice(0, 1);
    mapOf(config, "16414").Sequences = [stale];
    const read = readActivitySequenceDraft(config, ACTIVITY);
    assert.equal(read.items.length, 1, "one sequence, two contents under one id");
    const mapList = build(config, updateSequence(read, "501", { name: "Open app", steps: [command(SHIELD, "Home")] }));
    assert.deepEqual(mapOf(mapList, "16414").Sequences, mapOf(mapList, "16417").Sequences);
  });

  it("a delete removes every copy, the buttons that ran it, and a hold that ran it", () => {
    const config = withSequence();
    const smart = mapOf(config, "16414");
    sequenceKey(smart, 777, "Guide");
    const green = sequenceKey(smart, 777, "Info", { hold: true });
    const touch = mapOf(config, "16417");
    const soft = touch.Buttons.find((b) => b.__type === "SoftRemoteButton" && b.FunctionGroupType !== 2);
    soft.ButtonAction = { __type: "ButtonSequenceAction", SequenceId: 501, Order: 0, EventType: 0, Id: 0 };
    const read = readActivitySequenceDraft(config, ACTIVITY);
    assert.deepEqual(sequenceUsage(config, ACTIVITY, read.items[0]), { presses: 2, holds: 1 });
    const ids = [read.items[0].key, ...read.items[0].ids];
    const draft = removeSequence(read, "501");
    assert.equal(draft.items.length, 0);
    assert.equal(sequencesChanged(draft), true);
    // The editor drops the rows it shows; the save drops the rest.
    const screen = readTouchScreen(config, ACTIVITY);
    const softRows = rowsWithoutSequence(screen.rows, ids);
    assert.equal(softRows.length, screen.rows.length - 1);
    const mapList = buildTouchControlsMapList(config, { soft: { ...screen, rows: softRows }, sequences: draft }, { now: NOW });
    const smartAfter = mapOf(mapList, "16414");
    assert.deepEqual(mapOf(mapList, "16417").Sequences, []);
    assert.deepEqual(smartAfter.Sequences, []);
    assert.equal(smartAfter.Buttons.some((b) => b.ButtonKey === "Guide"), false, "the key that ran it is gone");
    const greenAfter = smartAfter.Buttons.find((b) => b.ButtonKey === "Info");
    assert.equal(greenAfter.ButtonLongPressAction, null, "the hold that ran it is cleared");
    assert.deepEqual(greenAfter.ButtonAction, green.ButtonAction, "its press stays");
    assert.equal(mapOf(mapList, "16417").Buttons.some((b) => b.ButtonId === soft.ButtonId), false);
    assert.deepEqual(validateMapList(mapList, config), []);
  });

  it("a sequence it can't show is listed, refused for editing, and saved untouched", () => {
    const config = withSequence();
    const odd = { SequenceId: 502, Name: "Channel", Actions: [{ __type: "ButtonChannelAction", Order: 0, Channel: "7" }] };
    mapOf(config, "16417").Sequences.push(odd);
    const read = readActivitySequenceDraft(config, ACTIVITY);
    assert.equal(read.items[1].steps, null);
    assert.throws(() => updateSequence(read, "502", { name: "X", steps: [command(TV, "A")] }), /can't edit/);
    const draft = updateSequence(read, "501", { name: "Renamed", steps: read.items[0].steps });
    assert.equal(draft.items[1].dirty, false);
    const mapList = structuredClone(config.mapList);
    applySequenceDraft(mapList, ACTIVITY, draft, mapOf(mapList, "16417"), () => 9001);
    const touch = mapOf(mapList, "16417");
    assert.equal(touch.Sequences[0].Name, "Renamed");
    assert.deepEqual(touch.Sequences[1], odd, "the other sequence is exactly as the hub had it");
  });

  it("editor rows follow a rename and a delete", () => {
    const rows = [
      { buttonKey: "Red", action: { kind: "sequence", sequenceId: "777", name: "Open app" }, pressMode: "standard", longPress: null },
      { buttonKey: "Green", action: { kind: "command", deviceId: TV, command: "Mute" }, pressMode: "custom", longPress: { kind: "sequence", sequenceId: "501", name: "Open app" } },
      { buttonKey: "Blue", action: { kind: "sequence", sequenceId: "9", name: "Other" }, pressMode: "standard", longPress: null },
    ];
    const renamed = rowsWithSequenceName(rows, ["501", "777"], "Open Plex");
    assert.equal(renamed[0].action.name, "Open Plex");
    assert.equal(renamed[1].longPress.name, "Open Plex");
    assert.equal(renamed[2], rows[2], "a row that runs another sequence is the same object");
    const left = rowsWithoutSequence(rows, ["501", "777"]);
    assert.deepEqual(left.map((r) => r.buttonKey), ["Green", "Blue"]);
    assert.equal(left[0].pressMode, "standard");
    assert.equal(left[0].longPress, null);
  });
});

describe("the Sequences tab in the Touch editor", () => {
  const view = readFileSync(new URL("../public/js/views/touch-screen.js", import.meta.url), "utf8");

  it("has the tab on screen remotes and on remotes without a screen", () => {
    assert.match(view, /\["sequences", `Sequences \(\$\{seqDraft\?\.items\.length \?\? 0\}\)`\]/);
    assert.match(view, /if \(activeTab === "sequences"\) return sequencesBody\(\);/);
  });

  it("offers add, remove, reorder, wait and Hold for, and disables Hold for on network commands", () => {
    for (const hook of ["data-seq-move", "data-seq-remove", "data-seq-delay", "data-seq-hold", 'data-seq="add-command"', 'data-seq="add-wait"']) {
      assert.ok(view.includes(hook), hook);
    }
    assert.match(view, /holdSupported\(byId\.get\(step\.deviceId\), step\.command\)/);
    assert.ok(view.includes("Hold time works with IR and Bluetooth devices."));
  });

  it("saves sequences with the rest, and its pickers offer the draft's sequences", () => {
    assert.match(view, /twins: twinEdits,\s+sequences: seqDraft,/);
    assert.equal(view.includes("readActivitySequences(hub.state.config"), false, "pickers read the draft, not the saved config");
    assert.equal(view.includes("Create one in the Android app"), false, "sequences are made on the web now");
  });
});
