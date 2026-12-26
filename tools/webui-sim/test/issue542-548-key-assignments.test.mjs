/*
 * #548 (@vtraveller): the on-screen buttons page hid the Exit key's long-press
 * sequence "as if nothing were assigned", and changing the press left it
 * unclear whether the long press survived.
 * #542 (@jluc2808, Elite): in the app's remote view the red and yellow keys
 * that have sequences assigned were not lit, though keys with commands were.
 *
 * A key with any action (a command, a sequence, a long press, a double press)
 * is assigned: every list names all of them and the remote view enables it,
 * and changing one never silently removes another.
 */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  ACTIVITY,
  DEVICE,
  SEQUENCE_ID,
  runsFixPc,
  sequenceKeysConfig,
} from "../fixtures/sequence-keys.mjs";
import {
  buildTouchControlsMapList,
  holdAfterPressChange,
  keyAssignments,
  readHardKeys,
  setCommand,
  setSequence,
} from "../public/js/views/touch-model.js";
import { activityKeys, validateMapList } from "../public/js/views/remote-model.js";
import { describe as describeAction, moreKeysMarkup, padMarkup } from "../public/js/views/remote-pad.js";

const names = {
  device: (id) => (String(id) === DEVICE ? "NVIDIA Game Console" : `Device ${id}`),
  activity: (id) => `Activity ${id}`,
};
const rowOf = (config, key, remote) => readHardKeys(config, ACTIVITY, remote ? { remote } : undefined).rows.find((r) => r.buttonKey === key);
const buttonOf = (markup, key) => new RegExp(`<button[^>]*data-key="${key}"[^>]*>`).exec(markup)?.[0] ?? "";

describe("#548: every list names everything a key does", () => {
  it("lists a press and its long-press sequence together (@vtraveller's Exit)", () => {
    const row = rowOf(sequenceKeysConfig(), "Exit");
    assert.deepEqual(keyAssignments(row, names), [
      "NVIDIA Game Console · F",
      "Hold: Runs “Fix PC”",
    ]);
  });

  it("lists a key that only has a long press instead of 'Not set'", () => {
    const row = rowOf(sequenceKeysConfig(), "Yellow");
    const lines = keyAssignments(row, names);
    assert.deepEqual(lines, ["No press", "Hold: Runs “Fix PC”"]);
    assert.ok(!lines.join(" ").includes("Not set"));
  });

  it("lists a double press that runs a sequence", () => {
    const row = rowOf(sequenceKeysConfig(), "Blue");
    assert.deepEqual(keyAssignments(row, names), [
      "NVIDIA Game Console · F",
      "Double press: Runs “Fix PC”",
    ]);
  });

  it("lists a sequence press", () => {
    assert.deepEqual(keyAssignments(rowOf(sequenceKeysConfig(), "Red"), names), ["Runs the sequence “Fix PC”"]);
  });

  /* The Touch's map with `buttonKey` replaced by one that has these actions. */
  function withKey(buttonKey, { press = null, hold = null, double = null }) {
    const config = sequenceKeysConfig();
    const map = config.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${ACTIVITY}`);
    map.Buttons = map.Buttons.filter((b) => b.ButtonKey !== buttonKey);
    map.Buttons.push({
      ButtonId: 1, __type: "HardRemoteButton", ButtonAction: press, ButtonLongPressAction: hold,
      ButtonDoublePressAction: double, FunctionGroupType: 0, ButtonState: 1, ButtonKey: buttonKey,
    });
    return config;
  }

  it("lists a press and a hold that the editor can't change as set, not as nothing", () => {
    const config = withKey("Green", {
      press: { __type: "ButtonActivityAction", "ActivityId-": 51908793, Order: 0, Id: 0, EventType: 1 },
      hold: { __type: "ButtonHomeControlAction", Order: 0, Id: 0, EventType: 2 },
    });
    const lines = keyAssignments(rowOf(config, "Green"), { ...names, activity: () => "Steam Deck" });
    assert.deepEqual(lines, ["Starts Steam Deck", "Hold: set another way"]);
  });

  it("lists a double press the editor can't show as set", () => {
    const config = withKey("Green", { press: null, double: { __type: "ButtonHomeControlAction", Order: 0, Id: 0, EventType: 3 } });
    assert.deepEqual(keyAssignments(rowOf(config, "Green"), names), ["No press", "Double press: set another way"]);
  });

  it("shows a key with nothing assigned as having no press", () => {
    assert.deepEqual(keyAssignments(rowOf(withKey("Green", {}), "Green"), names), ["No press"]);
  });
});

describe("#548: changing the press keeps the hold, and says so", () => {
  const sequenceHold = { kind: "sequence", sequenceId: String(SEQUENCE_ID), name: "Fix PC" };

  it("keeps a separate hold when the press moves to another command", () => {
    const next = holdAfterPressChange({ pressMode: "custom", longPress: sequenceHold }, { deviceId: DEVICE, command: "F1" });
    assert.deepEqual(next, { pressMode: "custom", longPress: sequenceHold, kept: true });
  });

  it("keeps a separate hold when the press moves to a one-shot command", () => {
    const next = holdAfterPressChange({ pressMode: "custom", longPress: sequenceHold }, { deviceId: DEVICE, command: "PowerToggle" });
    assert.equal(next.pressMode, "custom");
    assert.deepEqual(next.longPress, sequenceHold);
  });

  it("folds a hold that is the new press itself into one-shot", () => {
    const hold = { kind: "command", deviceId: DEVICE, command: "F1", functionId: 0 };
    const next = holdAfterPressChange({ pressMode: "custom", longPress: hold }, { deviceId: DEVICE, command: "F1", functionId: 0 });
    assert.equal(next.pressMode, "oneShot");
  });

  it("keeps Custom Hold with no hold picked yet when a press is picked (#828)", () => {
    assert.deepEqual(
      holdAfterPressChange({ pressMode: "custom", longPress: null }, { deviceId: DEVICE, command: "F1" }),
      { pressMode: "custom", longPress: null, kept: false },
    );
    assert.deepEqual(
      holdAfterPressChange({ pressMode: "custom", longPress: null }, { deviceId: DEVICE, command: "PowerToggle", functionId: 5 }),
      { pressMode: "custom", longPress: null, kept: false },
    );
  });

  it("gives a key with no separate hold the command's recommended mode, as before", () => {
    assert.deepEqual(
      holdAfterPressChange({ pressMode: "standard", longPress: null }, { deviceId: DEVICE, command: "F1" }),
      { pressMode: "standard", longPress: null, kept: false },
    );
    const oneShot = holdAfterPressChange({ pressMode: "standard", longPress: null }, { deviceId: DEVICE, command: "PowerToggle", functionId: 5 });
    assert.equal(oneShot.pressMode, "oneShot");
    assert.equal(oneShot.longPress.command, "PowerToggle");
    assert.equal(oneShot.kept, false);
  });

  it("setCommand on a sequence press keeps the key's separate hold", () => {
    const rows = readHardKeys(sequenceKeysConfig(), ACTIVITY).rows;
    const red = { ...rows.find((r) => r.buttonKey === "Red"), pressMode: "custom", longPress: sequenceHold };
    const draft = { activityId: ACTIVITY, rows: [red], nextKey: 1 };
    const next = setCommand(draft, "Red", { deviceId: DEVICE, command: "F1", functionId: 0 });
    assert.equal(next.rows[0].action.kind, "command");
    assert.equal(next.rows[0].pressMode, "custom");
    assert.deepEqual(next.rows[0].longPress, sequenceHold);
  });

  it("setSequence keeps a separate hold", () => {
    const rows = readHardKeys(sequenceKeysConfig(), ACTIVITY).rows;
    const exit = rows.find((r) => r.buttonKey === "Exit");
    const next = setSequence({ activityId: ACTIVITY, rows: [exit], nextKey: 1 }, "Exit", { sequenceId: "9", name: "Other" });
    assert.deepEqual(next.rows[0].longPress, sequenceHold);
  });
});

describe("#548: what is saved", () => {
  const sequenceHold = { kind: "sequence", sequenceId: String(SEQUENCE_ID), name: "Fix PC" };
  const touchOf = (mapList) => mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${ACTIVITY}`);

  it("saving another key leaves a hold-only key exactly as it was", () => {
    const config = sequenceKeysConfig();
    const read = readHardKeys(config, ACTIVITY);
    const mapList = buildTouchControlsMapList(config, { hard: { activityId: ACTIVITY, rows: read.rows, base: read.base } });
    const before = touchOf(config.mapList).Buttons.find((b) => b.ButtonKey === "Yellow");
    const after = touchOf(mapList).Buttons.find((b) => b.ButtonKey === "Yellow");
    assert.deepEqual(after, before);
    assert.equal(after.ButtonLongPressAction.__type, "ButtonSequenceAction");
  });

  it("giving a hold-only key a press keeps its hold", () => {
    const config = sequenceKeysConfig();
    const read = readHardKeys(config, ACTIVITY);
    const rows = read.rows.map((row) => {
      if (row.buttonKey !== "Yellow") return row;
      const held = holdAfterPressChange({ pressMode: "custom", longPress: row.longPress }, { deviceId: DEVICE, command: "F1" });
      return {
        ...row,
        action: { kind: "command", deviceId: DEVICE, command: "F1", functionId: 0 },
        pressMode: held.pressMode,
        longPress: held.longPress,
        locked: false,
      };
    });
    const mapList = buildTouchControlsMapList(config, { hard: { activityId: ACTIVITY, rows, base: read.base } });
    const yellow = touchOf(mapList).Buttons.find((b) => b.ButtonKey === "Yellow");
    assert.equal(yellow.ButtonAction.CommandName, "F1");
    assert.equal(yellow.ButtonLongPressAction.__type, "ButtonSequenceAction");
    assert.equal(String(yellow.ButtonLongPressAction.SequenceId), String(SEQUENCE_ID));
    assert.deepEqual(validateMapList(mapList, config), []);
  });

  it("a new press keeps a hold the editor can't show, and the key's other fields (#828)", () => {
    const config = sequenceKeysConfig();
    const homeHold = { __type: "ButtonHomeControlAction", Order: 0, Id: 0, EventType: 2 };
    for (const map of config.mapList.ButtonMaps) {
      for (const b of map.Buttons ?? []) {
        if (b.ButtonKey === "Blue") Object.assign(b, { ButtonLongPressAction: homeHold, FutureField: "kept" });
      }
    }
    const before = structuredClone(touchOf(config.mapList).Buttons.find((b) => b.ButtonKey === "Blue"));
    const read = readHardKeys(config, ACTIVITY);
    const rows = read.rows.map((row) => {
      if (row.buttonKey !== "Blue") return row;
      assert.equal(row.holdOther, true);
      const pick = { deviceId: DEVICE, command: "F1", functionId: 0 };
      const held = holdAfterPressChange(row, pick);
      assert.deepEqual(held, { pressMode: "custom", longPress: null, kept: false });
      return { ...row, action: { kind: "command", ...pick }, pressMode: held.pressMode, longPress: held.longPress };
    });
    const mapList = buildTouchControlsMapList(config, { hard: { activityId: ACTIVITY, rows, base: read.base } });
    const blue = touchOf(mapList).Buttons.find((b) => b.ButtonKey === "Blue");
    assert.equal(blue.ButtonAction.CommandName, "F1");
    assert.deepEqual(blue.ButtonLongPressAction, homeHold);
    assert.deepEqual(blue.ButtonDoublePressAction, before.ButtonDoublePressAction);
    assert.equal(blue.FutureField, "kept");
  });

  it("moving Exit's press to another command keeps its sequence hold", () => {
    const config = sequenceKeysConfig();
    const read = readHardKeys(config, ACTIVITY);
    const rows = read.rows.map((row) => {
      if (row.buttonKey !== "Exit") return row;
      const pick = { deviceId: DEVICE, command: "F1", functionId: 0 };
      const held = holdAfterPressChange(row, pick);
      return { ...row, action: { kind: "command", ...pick }, pressMode: held.pressMode, longPress: held.longPress };
    });
    const mapList = buildTouchControlsMapList(config, { hard: { activityId: ACTIVITY, rows, base: read.base } });
    const exit = touchOf(mapList).Buttons.find((b) => b.ButtonKey === "Exit");
    assert.equal(exit.ButtonAction.CommandName, "F1");
    assert.equal(exit.ButtonLongPressAction.__type, "ButtonSequenceAction");
    assert.deepEqual(readHardKeys({ ...config, mapList }, ACTIVITY).rows.find((r) => r.buttonKey === "Exit").longPress, sequenceHold);
  });
});

describe("#542: a key with any action is lit in the remote view", () => {
  const config = sequenceKeysConfig();
  const keys = activityKeys(config, ACTIVITY);

  it("lights a key whose press runs a sequence (@jluc2808's red key)", () => {
    const red = keys.get("Red");
    assert.ok(red, "Red is assigned");
    assert.deepEqual(red.press, { kind: "sequence", sequenceId: String(SEQUENCE_ID), name: "Fix PC" });
    assert.equal(red.hold, null);
  });

  it("lights a key that only has a long press (the yellow key)", () => {
    const yellow = keys.get("Yellow");
    assert.ok(yellow, "Yellow is assigned");
    assert.equal(yellow.press, null);
    assert.deepEqual(yellow.hold, { kind: "sequence", sequenceId: String(SEQUENCE_ID), name: "Fix PC" });
  });

  it("keeps a command press and shows its sequence hold", () => {
    const exit = keys.get("Exit");
    assert.deepEqual(exit.press, { deviceId: DEVICE, command: "F", functionId: 0 });
    assert.deepEqual(exit.hold, { kind: "sequence", sequenceId: String(SEQUENCE_ID), name: "Fix PC" });
  });

  it("does not light a key with nothing assigned", () => {
    const empty = sequenceKeysConfig();
    for (const map of empty.mapList.ButtonMaps) {
      for (const b of map.Buttons ?? []) {
        if (b.ButtonKey === "Yellow") b.ButtonLongPressAction = null;
      }
    }
    assert.equal(activityKeys(empty, ACTIVITY).has("Yellow"), false);
  });

  it("finds a sequence press from the other map's sequences when its own map holds none", () => {
    const split = sequenceKeysConfig();
    const smart = split.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16414Activity${ACTIVITY}`);
    smart.Sequences = [];
    const key = activityKeys(split, ACTIVITY).get("Red");
    assert.equal(key.press.kind, "sequence");
  });

  it("draws the red and yellow keys enabled, and names what they do", () => {
    const more = moreKeysMarkup(keys, { title: "Test" });
    const red = buttonOf(more, "Red");
    const yellow = buttonOf(more, "Yellow");
    const green = buttonOf(more, "Green");
    assert.ok(red && !/\sdisabled/.test(red), `Red is enabled: ${red}`);
    assert.ok(yellow && !/\sdisabled/.test(yellow), `Yellow is enabled: ${yellow}`);
    assert.match(red, /Fix PC/);
    assert.match(yellow, /hold/i);
    assert.match(yellow, /Fix PC/);
    assert.match(green, /\sdisabled/, "a key with nothing assigned stays off");
  });

  it("still draws the keypad with a sequence on the Exit key", () => {
    const pad = padMarkup(keys);
    assert.match(buttonOf(pad, "Exit"), /Fix PC/);
  });

  it("describes a sequence key without printing undefined", () => {
    const line = describeAction("Red", keys.get("Red").press);
    assert.doesNotMatch(line, /undefined/);
    assert.match(line, /Fix PC/);
  });

  it("an action that is only the sequence press lights it too (press is the sequence)", () => {
    const action = runsFixPc(1);
    assert.equal(action.SequenceId, SEQUENCE_ID);
  });
});
