// The Denon model: tags, ids and the device sets, without the DOM.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  denonAvrDeviceSet,
  denonAvrSpecs,
  denonConfigOf,
  denonFavouritesFromDevice,
  denonHeosDeviceSet,
  denonHeosSpecs,
  denonIdOf,
  denonInputsFromDevice,
  denonPairStateText,
  denonStatusText,
  isDenonAvrEntry,
  isDenonDevice,
  isDenonHeosEntry,
} from "../public/js/views/denon-model.js";

const avrEntry = (id, token, name = "Cinema") => ({
  Device: {
    Name: name,
    Manufacturer: "Denon",
    Model: "AVR-X3800H",
    AutoDetectedDevice: { Id: `melodious-denonavr-${id}` },
    Tokens: { Parameters: [{ Key: "{d}", Value: token }] },
  },
});
const heosEntry = (id, token, name = "Living Room") => ({
  Device: {
    Name: name,
    Manufacturer: "HEOS",
    Model: "HEOS 7",
    AutoDetectedDevice: { Id: `melodious-heos-${id}` },
    Tokens: { Parameters: [{ Key: "{d}", Value: token }] },
  },
});

describe("denon-model", () => {
  it("recognizes both kinds and reads ids from the {d} token", () => {
    const avr = avrEntry(1, "denonavr1a2b3c4d");
    const heos = heosEntry(2, "heos9abcdef0");
    assert.equal(isDenonAvrEntry(avr), true);
    assert.equal(isDenonHeosEntry(avr), false);
    assert.equal(isDenonHeosEntry(heos), true);
    assert.equal(isDenonDevice(avr), true);
    assert.equal(isDenonDevice(heos), true);
    assert.equal(isDenonDevice({ Device: { AutoDetectedDevice: { Id: "melodious-firetv-3" } } }), false);
    assert.equal(denonIdOf(avr), "denonavr1a2b3c4d");
    assert.equal(denonIdOf({ entry: heos }), "heos9abcdef0");
    assert.deepEqual(denonConfigOf(heos), {
      id: "heos9abcdef0", name: "Living Room", manufacturer: "HEOS", model: "HEOS 7", kind: "heos",
    });
  });

  it("builds receiver sets: add carries renamed inputs, remove drops", () => {
    const config = { deviceList: { DevicesWithFeatures: [avrEntry(1, "denonavr11111111")] } };
    assert.deepEqual(denonAvrSpecs(config).map((d) => d.entity), ["denonavr11111111"]);
    assert.deepEqual(denonHeosSpecs(config), []);
    const added = denonAvrDeviceSet(config, {
      add: {
        entity: "denonavr22222222",
        name: " Study ",
        manufacturer: "Marantz",
        model: "SR6015",
        inputs: [{ code: "HDMI1", name: "Apple TV" }],
      },
    });
    assert.deepEqual(added.devices.map((d) => d.entity), ["denonavr11111111", "denonavr22222222"]);
    assert.equal(added.devices[1].name, "Study");
    assert.deepEqual(added.devices[1].inputs, [{ code: "HDMI1", name: "Apple TV" }]);
    const removed = denonAvrDeviceSet(config, { remove: "denonavr11111111" });
    assert.deepEqual(removed.devices, []);
  });

  it("builds HEOS sets with favourites, independent of receivers", () => {
    const config = { deviceList: { DevicesWithFeatures: [avrEntry(1, "denonavr11111111"), heosEntry(2, "heos22222222")] } };
    const added = denonHeosDeviceSet(config, {
      add: { entity: "heos33333333", name: "Kitchen", favourites: [{ name: "Favourite Jazz FM", mid: "mid-jazz" }] },
    });
    assert.deepEqual(added.devices.map((d) => d.entity), ["heos22222222", "heos33333333"]);
    assert.equal(added.devices[1].favourites[0].name, "Favourite Jazz FM");
  });

  it("maps worker replies to writer inputs and favourites", () => {
    assert.deepEqual(
      denonInputsFromDevice({ inputs: [{ code: "HDMI1", name: "Apple TV" }, { code: "", name: "x" }, null] }),
      [{ code: "HDMI1", name: "Apple TV" }],
    );
    assert.deepEqual(
      denonFavouritesFromDevice({ favourites: [{ name: "Jazz FM", mid: "m1" }] }),
      [{ name: "Favourite Jazz FM", mid: "m1" }],
    );
  });

  it("status text distinguishes kinds and connection", () => {
    assert.match(denonStatusText({ connected: true, power: "on", input: "Apple TV", host: "192.168.1.50" }, { kind: "avr" }), /Connected · On · Apple TV/);
    assert.match(denonStatusText({ connected: true, power: "on", playstate: "play", host: "192.168.1.51" }, { kind: "heos" }), /Connected · On · play/);
    assert.match(denonStatusText({ connected: false, host: "192.168.1.50", error: "no answer" }, { kind: "avr" }), /Not connected/);
    assert.match(denonStatusText(null, { kind: "heos" }), /Not paired/);
  });

  it("pair state text names the device plainly", () => {
    assert.match(denonPairStateText("preparing", "Cinema"), /Contacting Cinema/);
    assert.equal(denonPairStateText("paired", "Cinema"), "");
  });
});
