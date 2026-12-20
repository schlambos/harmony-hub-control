/*
 * #248 part 2: held activity start/end steps on the web. Duration in ms on
 * a CommandActivityAction, null when off. The sequence reader the pickers use
 * must never drop a stored sequence Duration (the sequence step editor has
 * its own tests in sequence-editor.test.mjs).
 */

import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import {
  activityActionsJson,
  buildActivityGraph,
  draftButtonsFromMap,
  holdSupported,
  isWizardOwnedActivityMap,
  parseActivityActions,
  steppedHold,
} from "../public/js/wizard-model.js";
import { readActivitySequences } from "../public/js/views/touch-model.js";

const ROOT = dirname(fileURLToPath(import.meta.url));
const FIXTURE = JSON.parse(readFileSync(join(ROOT, "../fixtures/activity-config.json"), "utf8"));

describe("held activity steps (#248)", () => {
  it("writes Duration in ms on the right step, null when off, and reads back unchanged", () => {
    const steps = [
      { kind: "command", deviceId: "9", command: "1", holdMs: 1500 },
      { kind: "delay", seconds: 1 },
      { kind: "command", deviceId: "9", command: "2", holdMs: null },
    ];
    const json = activityActionsJson(steps);
    assert.equal(json[0].__type, "CommandActivityAction");
    assert.equal(json[0].Duration, 1500);
    assert.equal(json[0].CommandName, "1");
    assert.equal(json[1].Duration, 1, "a delay keeps its own seconds Duration");
    assert.equal(json[2].Duration, null);
    assert.deepEqual(parseActivityActions(json), steps);
  });

  it("keeps an existing off-grid Duration and leaves uneditable lists alone", () => {
    const raw = [
      { __type: "CommandActivityAction", ActionOrder: 0, "DeviceId-": 9, CommandName: "1", Duration: 1700 },
      { __type: "CommandActivityAction", ActionOrder: 1, "DeviceId-": 9, CommandName: "2", Duration: null },
      { __type: "CommandActivityAction", ActionOrder: 2, "DeviceId-": 9, CommandName: "3" },
    ];
    const parsed = parseActivityActions(raw);
    assert.deepEqual(parsed.map((s) => s.holdMs), [1700, null, null]);
    assert.equal(activityActionsJson(parsed)[0].Duration, 1700);
    assert.equal(
      parseActivityActions([{ __type: "ChannelActivityAction", ActionOrder: 0, ChannelNumber: "7" }]),
      null,
    );
    assert.equal(
      parseActivityActions([{ __type: "CommandActivityAction", ActionOrder: 0, "DeviceId-": 9, CommandName: "1", Duration: "long" }]),
      null,
      "a non-numeric Duration is kept untouched (unedited) rather than dropped",
    );
  });

  it("network commands cannot be held, IR and Bluetooth can", () => {
    const dev = (transport, commands) => ({
      id: "1",
      commands: commands.map(([name, network]) => ({ name, network })),
      entry: { Device: { Transport: transport } },
    });
    assert.equal(holdSupported(dev(1, [["1", false]]), "1"), true);
    assert.equal(holdSupported(dev(64, [["1", true]]), "1"), false);
    assert.equal(holdSupported(dev(32, [["1", false]]), "1"), true);
    // Sony-style 65: its IR commands hold, its IP commands do not.
    const sony = dev(65, [["1", false], ["Netflix", true]]);
    assert.equal(holdSupported(sony, "1"), true);
    assert.equal(holdSupported(sony, "Netflix"), false);
    assert.equal(holdSupported(dev(64, []), "Missing"), false);
    assert.equal(holdSupported(dev(1, []), "Missing"), true);
    assert.equal(holdSupported(null, "1"), false);
  });

  it("stepper walks off, half-second steps, and the five-second cap", () => {
    assert.equal(steppedHold(null, 1), 500);
    assert.equal(steppedHold(null, -1), null);
    assert.equal(steppedHold(500, -1), null);
    assert.equal(steppedHold(1000, 1), 1500);
    assert.equal(steppedHold(5000, 1), 5000);
    assert.equal(steppedHold(1700, 1), 2000);
    assert.equal(steppedHold(1700, -1), 1500);
  });

  it("buildActivityGraph writes edited steps and keeps uneditable ones byte-for-byte", () => {
    const config = structuredClone(FIXTURE);
    const activity = config.activityList.Activities[0];
    const activityId = String(activity["Id-"]);
    const channelSteps = [{ __type: "ChannelActivityAction", ActionOrder: 0, ChannelNumber: "7" }];
    activity.EnterActions = structuredClone(channelSteps);
    const surface = config.mapList.ButtonMaps.find((m) => isWizardOwnedActivityMap(m, activityId));
    const draft = {
      name: activity.Name,
      type: Number(activity.Type ?? 1),
      roles: (activity.Roles ?? []).map((r) => ({
        deviceId: String(r["DeviceId-"]),
        roleType: String(r.__type ?? ""),
        input: r.SelectedInput?.Name ?? "",
        powerDelay: r.NextDevicePowerOnDelay ?? "",
      })),
      buttons: draftButtonsFromMap(surface),
      enterSteps: parseActivityActions(activity.EnterActions),
      leaveSteps: [{ kind: "command", deviceId: "9", command: "1", holdMs: 1500 }],
    };
    assert.equal(draft.enterSteps, null, "channel steps stay uneditable");
    const graph = buildActivityGraph({ config, draft, editId: activityId });
    const out = graph.activityList.Activities.find((a) => String(a["Id-"]) === activityId);
    assert.deepEqual(out.EnterActions, channelSteps);
    assert.equal(out.LeaveActions[0].Duration, 1500);
    assert.deepEqual(parseActivityActions(out.LeaveActions), draft.leaveSteps);
  });

  it("a stored sequence step Duration is never dropped by the web sequence reader", () => {
    const config = structuredClone(FIXTURE);
    const map = config.mapList.ButtonMaps.find((m) => String(m.ButtonMapIdentifier ?? "").startsWith("16417Activity"));
    assert.ok(map, "fixture needs a 16417Activity map");
    const activityId = String(map["ActivityId-"]);
    map.Sequences = [{
      SequenceId: 501,
      Name: "Open app",
      Actions: [
        { __type: "ButtonCommandAction", Order: 0, "DeviceId-": 9, CommandName: "1", Duration: 1500 },
        { __type: "ButtonDelayAction", Order: 1, Duration: 1 },
      ],
    }];
    const [sequence] = readActivitySequences(config, activityId);
    assert.equal(sequence.steps[0].Duration, 1500);
  });
});
