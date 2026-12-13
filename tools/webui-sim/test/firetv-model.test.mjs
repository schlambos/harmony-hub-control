// The Fire TV model: tags, ids and the device set, without the DOM.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  fireTvDeviceSet,
  fireTvIdOf,
  fireTvPairStateText,
  fireTvSpecs,
  fireTvStatusText,
  isFireTvEntry,
} from "../public/js/views/firetv-model.js";

const entry = (id, token, name = "Den TV") => ({
  Device: {
    Name: name,
    AutoDetectedDevice: { Id: `melodious-firetv-${id}` },
    Tokens: { Parameters: [{ Key: "{d}", Value: token }] },
  },
});

describe("firetv-model", () => {
  it("recognizes Fire TV entries and reads their id from the {d} token", () => {
    const e = entry(39000200, "firetv1a2b3c4d");
    assert.equal(isFireTvEntry(e), true);
    assert.equal(isFireTvEntry({ Device: { AutoDetectedDevice: { Id: "melodious-androidtv-1" } } }), false);
    assert.equal(fireTvIdOf(e), "firetv1a2b3c4d");
    assert.equal(fireTvIdOf({ Device: {} }), "");
  });

  it("builds the device set: add replaces, remove drops", () => {
    const config = { deviceList: { DevicesWithFeatures: [entry(1, "firetv11111111"), entry(2, "firetv22222222", "Bedroom")] } };
    assert.deepEqual(fireTvSpecs(config).map((d) => d.entity), ["firetv11111111", "firetv22222222"]);
    const added = fireTvDeviceSet(config, { add: { entity: "firetv33333333", name: " Kitchen " } });
    assert.deepEqual(added.devices.map((d) => [d.entity, d.name]), [
      ["firetv11111111", "Den TV"],
      ["firetv22222222", "Bedroom"],
      ["firetv33333333", "Kitchen"],
    ]);
    const replaced = fireTvDeviceSet(config, { add: { entity: "firetv11111111", name: "Den Renamed" } });
    assert.equal(replaced.devices.length, 2);
    assert.equal(replaced.devices[1].name, "Den Renamed");
    const removed = fireTvDeviceSet(config, { remove: "firetv11111111" });
    assert.deepEqual(removed.devices.map((d) => d.entity), ["firetv22222222"]);
  });

  it("says the prompt words while checking, plainly", () => {
    assert.match(fireTvPairStateText("checking", "Den"), /Allow USB debugging/);
    assert.match(fireTvPairStateText("preparing", ""), /Getting the hub ready/);
    assert.match(fireTvPairStateText("connecting", "Den"), /Connecting to Den/);
  });

  it("status text distinguishes connected from not", () => {
    assert.match(fireTvStatusText({ connected: true, on: true, host: "192.168.1.40" }), /Connected · On/);
    assert.match(fireTvStatusText({ connected: false, host: "192.168.1.40", error: "x" }), /Not connected/);
    assert.match(fireTvStatusText(null), /Not paired/);
  });
});
