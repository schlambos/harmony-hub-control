/*
 * #547 (@vtraveller, Ultimate): in the Advanced Editor a key whose long press
 * is a ButtonSequenceAction ("Fix PC", SequenceId 1726010) showed as
 * "Unavailable device  — saved command", and its field offered nothing to
 * reassign it to. The new editor (js/views/advanced-editor-model.js) names
 * the sequence, offers the map's sequences beside the device commands in its
 * picker, and moves the key to either.
 */
import { describe, it, beforeEach } from "node:test";
import assert from "node:assert/strict";
import {
  ACTIVITY,
  DEVICE,
  SEQUENCE_ID,
  fixPcSequence,
  sequenceKeysConfig,
} from "../fixtures/sequence-keys.mjs";
import { actionLabel, pickerRows, samePick, setAction, slicesOf } from "../public/js/views/advanced-editor-model.js";
import { createAllocator } from "../public/js/wizard-model.js";

const key = (map, buttonKey) => map.Buttons.find((b) => b.ButtonKey === buttonKey);
const DEVICES = (config) => config.deviceList.DevicesWithFeatures.map((e) => ({
  id: String(e.Device["Id-"]), name: e.Device.Name, commands: (e.Commands ?? []).map((c) => ({ name: c.Name, functionId: c["FunctionId-"] })),
}));

describe("#547: sequences in the Advanced Editor", () => {
  let config;
  let draft;
  let touchAt;
  let smartAt;
  let touch;
  let smart;

  beforeEach(() => {
    config = sequenceKeysConfig();
    draft = structuredClone(slicesOf(config, ACTIVITY));
    touchAt = draft.maps.findIndex((m) => m.ButtonMapIdentifier === `16417Activity${ACTIVITY}`);
    smartAt = draft.maps.findIndex((m) => m.ButtonMapIdentifier === `16414Activity${ACTIVITY}`);
    touch = draft.maps[touchAt];
    smart = draft.maps[smartAt];
  });

  const set = (at, buttonKey, field, pick, from) => setAction(draft, at, draft.maps[at].Buttons.indexOf(key(draft.maps[at], buttonKey)), field, pick, createAllocator(config), from);

  it("names a long press that runs a sequence by the sequence's name", () => {
    const exit = key(touch, "Exit");
    assert.equal(exit.ButtonLongPressAction.__type, "ButtonSequenceAction");
    assert.match(actionLabel(exit.ButtonLongPressAction, touch, config), /^Sequence “Fix PC” \(\d+ steps\)$/);
    assert.doesNotMatch(actionLabel(exit.ButtonLongPressAction, touch, config), /Unavailable/);
  });

  it("still names the press that sends a command", () => {
    assert.equal(actionLabel(key(touch, "Exit").ButtonAction, touch, config), "NVIDIA Game Console: F");
  });

  it("names a sequence press and a sequence double press the same way", () => {
    const label = actionLabel(key(touch, "Exit").ButtonLongPressAction, touch, config);
    assert.equal(actionLabel(key(touch, "Red").ButtonAction, touch, config), label);
    assert.equal(actionLabel(key(touch, "Blue").ButtonDoublePressAction, touch, config), label);
  });

  it("says so when a press names a sequence its map doesn't hold", () => {
    const action = { __type: "ButtonSequenceAction", SequenceId: 424242, EventType: 2, Order: 0, Id: 0 };
    assert.equal(actionLabel(action, touch, config), "Sequence 424242, not in this map");
  });

  it("offers the map's sequences on their own chip, and every device's commands on theirs", () => {
    assert.deepEqual(pickerRows(draft, touchAt, "seq", DEVICES(config)).map((r) => r.label), ["Fix PC"]);
    assert.ok(pickerRows(draft, touchAt, DEVICE, DEVICES(config)).some((r) => r.label === "F"));
  });

  it("keeps two sequences that share a name apart", () => {
    touch.Sequences.push({ ...fixPcSequence(), SequenceId: 777 });
    assert.deepEqual(pickerRows(draft, touchAt, "seq", DEVICES(config)).map((r) => r.label), [`Fix PC (${SEQUENCE_ID})`, "Fix PC (777)"]);
  });

  it("marks the row in use", () => {
    const rows = pickerRows(draft, touchAt, "seq", DEVICES(config));
    assert.equal(samePick(key(touch, "Exit").ButtonLongPressAction, rows[0].pick), true);
    assert.equal(samePick(key(touch, "Exit").ButtonAction, rows[0].pick), false);
  });

  it("reassigns a long press that runs a sequence to a device command", () => {
    const command = DEVICES(config).find((d) => d.id === DEVICE).commands.find((c) => c.name === "InputHdmi2");
    set(touchAt, "Exit", "ButtonLongPressAction", { kind: "command", deviceId: DEVICE, command });
    const exit = key(touch, "Exit");
    const hold = exit.ButtonLongPressAction;
    assert.equal(hold.__type, "ButtonCommandAction");
    assert.equal(hold.CommandName, "InputHdmi2");
    assert.equal(String(hold["DeviceId-"]), DEVICE);
    assert.equal(hold.EventType, 2);
    assert.equal("SequenceId" in hold, false, "no stale SequenceId on a command");
    assert.equal(exit.ButtonAction.CommandName, "F", "the press is untouched");
  });

  it("reassigns a command press to the sequence", () => {
    set(touchAt, "Blue", "ButtonAction", { kind: "sequence", sequenceId: SEQUENCE_ID });
    const blue = key(touch, "Blue");
    assert.equal(blue.ButtonAction.__type, "ButtonSequenceAction");
    assert.equal(String(blue.ButtonAction.SequenceId), String(SEQUENCE_ID));
    assert.equal(blue.ButtonAction.EventType, 1);
    assert.equal(blue.ButtonDoublePressAction.__type, "ButtonSequenceAction", "the double press stays");
  });

  it("clears an assignment with the picker's Nothing", () => {
    set(touchAt, "Exit", "ButtonLongPressAction", null);
    assert.equal(key(touch, "Exit").ButtonLongPressAction, null);
  });

  it("takes a sequence another map of the activity holds along (the engine looks in the key's own map)", () => {
    smart.Sequences = [];
    key(smart, "Exit").ButtonLongPressAction = null;
    const row = pickerRows(draft, smartAt, "seq", DEVICES(config)).find((r) => r.label === "Fix PC");
    assert.ok(row, "offered from the Touch's map");
    assert.equal(set(smartAt, "Exit", "ButtonLongPressAction", row.pick, row.from), true);
    assert.equal(String(key(smart, "Exit").ButtonLongPressAction.SequenceId), String(SEQUENCE_ID));
    assert.equal(smart.Sequences.length, 1, "copied into this map");
    assert.equal(smart.Sequences[0].Name, "Fix PC");
  });
});
