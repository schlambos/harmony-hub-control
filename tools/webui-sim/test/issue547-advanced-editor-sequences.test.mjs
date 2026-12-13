/*
 * #547 (@vtraveller, Ultimate): in the Advanced Editor a key whose long press
 * is a ButtonSequenceAction ("Fix PC", SequenceId 1726010) showed as
 * "Unavailable device  — saved command", and its field offered nothing to
 * reassign it to. The field must name the sequence, list the map's sequences
 * with the device commands, and let the user move the key to either.
 */
import { describe, it, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";
import {
  ACTIVITY,
  DEVICE,
  SEQUENCE_ID,
  fixPcSequence,
  sequenceKeysConfig,
} from "../fixtures/sequence-keys.mjs";

const source = readFileSync(new URL("../../../payload/web/activity-ui.js", import.meta.url), "utf8");

function load() {
  const context = {
    __HARMONY_ACTIVITY_TEST__: {},
    // The editor reads its page through document; no page here.
    document: { getElementById: () => null },
  };
  vm.createContext(context);
  vm.runInContext(source, context, { filename: "activity-ui.js" });
  return context.__HARMONY_ACTIVITY_TEST__.api;
}

const key = (map, buttonKey) => map.Buttons.find((b) => b.ButtonKey === buttonKey);
const mapNamed = (config, identifier) => config.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === identifier);

describe("#547: sequences in the Advanced Editor", () => {
  let api;
  let config;
  let touch; // the 16417 map the reporters edit
  let smart; // the 16414 map

  beforeEach(() => {
    api = load();
    config = sequenceKeysConfig();
    touch = mapNamed(config, `16417Activity${ACTIVITY}`);
    smart = mapNamed(config, `16414Activity${ACTIVITY}`);
    api.state.config = config;
    api.state.selectedId = ACTIVITY;
    api.buildCommandCatalog();
    api.state.selectedMap = api.state.config.mapList.ButtonMaps
      .filter((m) => String(m["ActivityId-"]) === ACTIVITY)
      .indexOf(touch);
  });

  it("names a long press that runs a sequence by the sequence's name", () => {
    const exit = key(touch, "Exit");
    assert.equal(exit.ButtonLongPressAction.__type, "ButtonSequenceAction");
    assert.equal(api.actionValue(exit.ButtonLongPressAction, touch), "Sequence — Fix PC");
    assert.doesNotMatch(api.actionValue(exit.ButtonLongPressAction, touch), /Unavailable/);
  });

  it("still names the press that sends a command", () => {
    assert.equal(api.actionValue(key(touch, "Exit").ButtonAction, touch), "NVIDIA Game Console — F");
  });

  it("names a sequence press and a sequence double press the same way", () => {
    assert.equal(api.actionValue(key(touch, "Red").ButtonAction, touch), "Sequence — Fix PC");
    assert.equal(api.actionValue(key(touch, "Blue").ButtonDoublePressAction, touch), "Sequence — Fix PC");
  });

  it("says so when a press names a sequence its map doesn't hold", () => {
    const action = { __type: "ButtonSequenceAction", SequenceId: 424242, EventType: 2, Order: 0, Id: 0 };
    assert.equal(api.actionValue(action, touch), "Sequence — 424242 (not saved on this remote)");
  });

  it("offers the map's sequences, then every device command, and a way to clear", () => {
    const labels = api.actionChoiceLabels(touch);
    assert.equal(labels[0], "— Unassigned —");
    assert.equal(labels[1], "Sequence — Fix PC");
    assert.ok(labels.includes("NVIDIA Game Console — F"));
    assert.ok(labels.length > 3, "the device commands follow the sequences");
  });

  it("keeps two sequences that share a name apart", () => {
    touch.Sequences.push({ ...fixPcSequence(), SequenceId: 777 });
    const labels = Array.from(api.actionChoiceLabels(touch)).filter((l) => l.startsWith("Sequence — "));
    assert.deepEqual(labels, [`Sequence — Fix PC (${SEQUENCE_ID})`, "Sequence — Fix PC (777)"]);
  });

  it("reassigns a long press that runs a sequence to a device command", () => {
    const exit = key(touch, "Exit");
    const index = touch.Buttons.indexOf(exit);
    api.setButtonAction(index, "ButtonLongPressAction", "NVIDIA Game Console — InputHdmi2");
    const hold = exit.ButtonLongPressAction;
    assert.equal(hold.__type, "ButtonCommandAction");
    assert.equal(hold.CommandName, "InputHdmi2");
    assert.equal(String(hold["DeviceId-"]), DEVICE);
    assert.equal(hold.EventType, 2);
    assert.equal("SequenceId" in hold, false, "no stale SequenceId on a command");
    // The press is untouched.
    assert.equal(exit.ButtonAction.CommandName, "F");
  });

  it("reassigns a command press to the sequence", () => {
    const blue = key(touch, "Blue");
    api.setButtonAction(touch.Buttons.indexOf(blue), "ButtonAction", "Sequence — Fix PC");
    assert.equal(blue.ButtonAction.__type, "ButtonSequenceAction");
    assert.equal(String(blue.ButtonAction.SequenceId), String(SEQUENCE_ID));
    assert.equal(blue.ButtonAction.EventType, 1);
    // The double press stays.
    assert.equal(blue.ButtonDoublePressAction.__type, "ButtonSequenceAction");
  });

  it("clears an assignment from the list's own Unassigned entry", () => {
    const exit = key(touch, "Exit");
    api.setButtonAction(touch.Buttons.indexOf(exit), "ButtonLongPressAction", "— Unassigned —");
    assert.equal(exit.ButtonLongPressAction, null);
  });

  it("leaves an assignment alone when its field is left untouched", () => {
    const exit = key(touch, "Exit");
    const before = JSON.stringify(exit);
    api.setButtonAction(touch.Buttons.indexOf(exit), "ButtonLongPressAction", "", { untouched: true });
    assert.equal(JSON.stringify(exit), before);
  });

  it("takes a sequence another map of the activity holds along (the engine looks in the key's own map)", () => {
    smart.Sequences = [];
    const smartExit = key(smart, "Exit");
    smartExit.ButtonLongPressAction = null;
    api.state.selectedMap = api.state.config.mapList.ButtonMaps
      .filter((m) => String(m["ActivityId-"]) === ACTIVITY)
      .indexOf(smart);
    assert.ok(api.actionChoiceLabels(smart).includes("Sequence — Fix PC"), "offered from the Touch's map");
    api.setButtonAction(smart.Buttons.indexOf(smartExit), "ButtonLongPressAction", "Sequence — Fix PC");
    assert.equal(String(smartExit.ButtonLongPressAction.SequenceId), String(SEQUENCE_ID));
    assert.equal(smart.Sequences.length, 1, "copied into this map");
    assert.equal(smart.Sequences[0].Name, "Fix PC");
  });

  it("refuses text that is neither a command nor a sequence and keeps the assignment", () => {
    const exit = key(touch, "Exit");
    const before = JSON.stringify(exit.ButtonLongPressAction);
    api.setButtonAction(touch.Buttons.indexOf(exit), "ButtonLongPressAction", "Nintendo");
    assert.equal(JSON.stringify(exit.ButtonLongPressAction), before);
  });
});
