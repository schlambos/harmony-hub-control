/*
 * #629 (2.6.0-rc4, Harmony Ultimate): in an activity's On-Screen Buttons
 * page, the Hard keys tab deleted a key's existing hold when the owner
 * picked One-shot or Standard for the press. A hold set in the advanced
 * editor (its Hold tab writes ButtonLongPressAction independently of the
 * press) vanished without being told, sequence holds included.
 *
 * Choosing a press mode must keep a separate hold, as choosing another
 * press command already does (#548 holdAfterPressChange): the key stays
 * Custom Hold, and the sheet says its hold stays. A hold that is the
 * press itself (one-shot self-long) is not a separate hold.
 */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import {
  ACTIVITY,
  DEVICE,
  SEQUENCE_ID,
  sequenceKeysConfig,
} from "../fixtures/sequence-keys.mjs";
import {
  buildTouchControlsMapList,
  holdAfterModeChange,
  keyAssignments,
  readHardKeys,
} from "../public/js/views/touch-model.js";
import { activityKeys, validateMapList } from "../public/js/views/remote-model.js";

const sequenceHold = { kind: "sequence", sequenceId: String(SEQUENCE_ID), name: "Fix PC" };
const commandHold = { kind: "command", deviceId: DEVICE, command: "InputHdmi2", functionId: 0 };
const pressF = { kind: "command", deviceId: DEVICE, command: "F", functionId: 0 };
const names = {
  device: (id) => (String(id) === DEVICE ? "NVIDIA Game Console" : `Device ${id}`),
  activity: (id) => `Activity ${id}`,
};
const touchOf = (mapList) => mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === `16417Activity${ACTIVITY}`);
const exitOf = (mapList) => touchOf(mapList).Buttons.find((b) => b.ButtonKey === "Exit");

/* Exit's row with its press mode set to `mode` through the same transition
   the hard-key sheet's mode chips make, then saved. */
function savedExitWithMode(mode, mutate = (row) => row) {
  const config = sequenceKeysConfig();
  const read = readHardKeys(config, ACTIVITY);
  const rows = read.rows.map((row) => {
    if (row.buttonKey !== "Exit") return row;
    const start = mutate({ ...row });
    const next = holdAfterModeChange(start, mode, start.action?.kind === "command" ? start.action : null);
    return { ...start, pressMode: next.pressMode, longPress: next.longPress };
  });
  const mapList = buildTouchControlsMapList(config, { hard: { activityId: ACTIVITY, rows, base: read.base } });
  return { config, mapList };
}

describe("#629: choosing One-shot or Standard keeps a separate hold", () => {
  it("keeps a sequence hold after Standard", () => {
    const next = holdAfterModeChange({ pressMode: "custom", longPress: sequenceHold }, "standard", pressF);
    assert.deepEqual(next, { pressMode: "custom", longPress: sequenceHold, kept: true });
  });

  it("keeps a sequence hold after One-shot", () => {
    const next = holdAfterModeChange({ pressMode: "custom", longPress: sequenceHold }, "oneShot", pressF);
    assert.deepEqual(next, { pressMode: "custom", longPress: sequenceHold, kept: true });
  });

  it("keeps a command hold after Standard and after One-shot", () => {
    for (const mode of ["standard", "oneShot"]) {
      const next = holdAfterModeChange({ pressMode: "custom", longPress: commandHold }, mode, pressF);
      assert.equal(next.pressMode, "custom", mode);
      assert.deepEqual(next.longPress, commandHold, mode);
      assert.equal(next.kept, true, mode);
    }
  });

  it("still gives a key with no separate hold the mode it picked", () => {
    assert.deepEqual(
      holdAfterModeChange({ pressMode: "standard", longPress: null }, "standard", pressF),
      { pressMode: "standard", longPress: null, kept: false },
    );
    const oneShot = holdAfterModeChange({ pressMode: "standard", longPress: null }, "oneShot", pressF);
    assert.equal(oneShot.pressMode, "oneShot");
    assert.deepEqual(oneShot.longPress, pressF);
    assert.equal(oneShot.kept, false);
  });

  it("treats a self-long as one-shot, not as a separate hold to keep", () => {
    assert.deepEqual(
      holdAfterModeChange({ pressMode: "oneShot", longPress: { ...pressF } }, "standard", pressF),
      { pressMode: "standard", longPress: null, kept: false },
    );
    const oneShot = holdAfterModeChange({ pressMode: "custom", longPress: { ...pressF } }, "oneShot", pressF);
    assert.equal(oneShot.pressMode, "oneShot");
    assert.deepEqual(oneShot.longPress, pressF);
  });

  it("Custom Hold keeps the hold that is already there", () => {
    assert.deepEqual(
      holdAfterModeChange({ pressMode: "custom", longPress: sequenceHold }, "custom", pressF),
      { pressMode: "custom", longPress: sequenceHold, kept: false },
    );
  });
});

describe("#629: what is saved from the hard-keys tab", () => {
  for (const mode of ["standard", "oneShot"]) {
    it(`Exit's sequence hold is still its ButtonLongPressAction after ${mode}`, () => {
      const { config, mapList } = savedExitWithMode(mode);
      const exit = exitOf(mapList);
      assert.equal(exit.ButtonAction.CommandName, "F");
      assert.equal(exit.ButtonLongPressAction.__type, "ButtonSequenceAction");
      assert.equal(String(exit.ButtonLongPressAction.SequenceId), String(SEQUENCE_ID));
      assert.equal(exit.ButtonLongPressAction.EventType, 2);
      assert.deepEqual(validateMapList(mapList, config), []);
    });

    it(`the sequence hold still shows after ${mode}`, () => {
      const { config, mapList } = savedExitWithMode(mode);
      const row = readHardKeys({ ...config, mapList }, ACTIVITY).rows.find((r) => r.buttonKey === "Exit");
      assert.deepEqual(row.longPress, sequenceHold);
      assert.deepEqual(keyAssignments(row, names), [
        "NVIDIA Game Console · F",
        "Hold: Runs “Fix PC”",
      ]);
      assert.deepEqual(activityKeys({ ...config, mapList }, ACTIVITY).get("Exit").hold, sequenceHold);
    });
  }

  it("a hold picked on the hard-keys tab is written as ButtonLongPressAction", () => {
    // Custom Hold, then the sheet's hold picker sets longPick (its
    // data-h-long-command handler); saving that row writes EventType 2.
    const config = sequenceKeysConfig();
    const read = readHardKeys(config, ACTIVITY);
    const rows = read.rows.map((row) => {
      if (row.buttonKey !== "Exit") return row;
      const custom = holdAfterModeChange({ pressMode: "standard", longPress: null }, "custom", row.action);
      return { ...row, pressMode: custom.pressMode, longPress: commandHold };
    });
    const mapList = buildTouchControlsMapList(config, { hard: { activityId: ACTIVITY, rows, base: read.base } });
    const exit = exitOf(mapList);
    assert.equal(exit.ButtonAction.CommandName, "F");
    assert.equal(exit.ButtonLongPressAction.__type, "ButtonCommandAction");
    assert.equal(exit.ButtonLongPressAction.CommandName, "InputHdmi2");
    assert.equal(String(exit.ButtonLongPressAction["DeviceId-"]), DEVICE);
    assert.equal(exit.ButtonLongPressAction.EventType, 2);
  });

  it("the hard-key sheet's mode chips keep the hold instead of clearing it", () => {
    const source = readFileSync(new URL("../public/js/views/touch-screen.js", import.meta.url), "utf8");
    const handler = source.slice(source.indexOf('closest("[data-h-modebtn]")'), source.indexOf('closest("[data-h-modebtn]")') + 500);
    assert.match(handler, /holdAfterModeChange\(\{ pressMode, longPress: longPick \}, mb\.dataset\.hModebtn, pick\)/);
    assert.doesNotMatch(handler, /longPick = null/);
    assert.doesNotMatch(handler, /longPick = \{ \.\.\.pick \}/);
  });
});
