import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { pairingInstruction, pairingView, RADIO_NOTICE, usesRadio } from "../public/js/views/plugin-pairing-model.js";

const manifest = JSON.parse(readFileSync(new URL("../../../payload/plugins/com.melodious.wii/manifest.json", import.meta.url), "utf8"));

describe("generic plugin radio and pairing model", () => {
  it("shows radio use only for packages that declare it", () => {
    assert.equal(usesRadio(manifest), true);
    assert.equal(usesRadio({ capabilities: ["lan", "state"] }), false);
    assert.equal(RADIO_NOTICE, "Uses the hub's Bluetooth radio");
  });

  it("uses the manifest's generic SYNC instruction and Find console action", () => {
    assert.match(pairingInstruction(manifest.types[0]), /SYNC mode, then choose Find console/);
    assert.equal(manifest.types[0].pairing.actionLabel, "Find console");
  });

  it("maps progress, success values and plain errors", () => {
    assert.equal(pairingView({ result: { state: "searching" } }).message, "Searching for the console…");
    assert.equal(pairingView({ result: { state: "connecting" } }).message, "Console found. Pairing…");
    const success = pairingView({ result: {
      state: "success", sessionId: "pair1", settings: { values: { mac: "AA:BB:CC:11:22:33" } },
    } });
    assert.equal(success.done, true);
    assert.equal(success.ok, true);
    assert.equal(success.values.mac, "AA:BB:CC:11:22:33");
    const failure = pairingView({ result: { state: "error", error: "The Wii refused pairing." } });
    assert.equal(failure.done, true);
    assert.equal(failure.ok, false);
    assert.equal(failure.message, "The Wii refused pairing.");
  });

  it("ships lowercase command and state IDs with discrete power", () => {
    const type = manifest.types[0];
    assert.deepEqual(type.commands.map((command) => command.id), ["poweron", "poweroff", "powertoggle"]);
    assert.deepEqual(type.power, { mode: "discrete", on: "poweron", off: "poweroff" });
    for (const field of [...type.commands, ...type.state, ...type.settings]) {
      assert.match(field.id, /^[a-z0-9][a-z0-9_-]*$/);
    }
  });
});
