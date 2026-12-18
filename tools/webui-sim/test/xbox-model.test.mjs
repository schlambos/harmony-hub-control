import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  XBOX_TAG,
  isXboxDevice,
  isXboxEntry,
  xboxDeviceSet,
  xboxIdOf,
  xboxPairStateText,
  xboxSpecs,
  xboxStatusText,
} from "../public/js/views/xbox-model.js";

const xboxEntry = (id, token, name) => ({
  Device: {
    "Id-": id,
    Name: name,
    Manufacturer: "Microsoft",
    Model: "Xbox",
    Transport: 64,
    Tokens: { Parameters: [{ Key: "{d}", Value: token }] },
    AutoDetectedDevice: { Id: `${XBOX_TAG}${id}` },
  },
  Commands: [{ Name: "PowerOn" }, { Name: "PowerOff" }],
});

const otherEntry = {
  Device: {
    "Id-": 39000020,
    Name: "Den TV",
    Manufacturer: "LG",
    Transport: 64,
    Tokens: { Parameters: [{ Key: "{d}", Value: "webos1" }] },
    AutoDetectedDevice: { Id: "melodious-webos-39000020" },
  },
};

const config = { deviceList: { DevicesWithFeatures: [otherEntry, xboxEntry(39000021, "xbox1a2b3c4d", "Cinema Xbox")] } };

describe("xbox device model", () => {
  it("recognises Xbox entries and reads the worker id from the {d} token", () => {
    assert.equal(isXboxEntry(config.deviceList.DevicesWithFeatures[1]), true);
    assert.equal(isXboxEntry(otherEntry), false);
    assert.equal(isXboxDevice({ entry: config.deviceList.DevicesWithFeatures[1] }), true);
    assert.equal(xboxIdOf(config.deviceList.DevicesWithFeatures[1]), "xbox1a2b3c4d");
    assert.equal(xboxIdOf(otherEntry), "webos1");
  });

  it("lists only Xbox consoles as writer specs", () => {
    assert.deepEqual(xboxSpecs(config), [{ entity: "xbox1a2b3c4d", name: "Cinema Xbox" }]);
  });

  it("builds the whole set for saving, replacing the same console", () => {
    const set = xboxDeviceSet(config, { add: { entity: "xbox1a2b3c4d", name: "Movie Xbox" } });
    assert.deepEqual(set, { devices: [{ entity: "xbox1a2b3c4d", name: "Movie Xbox" }] });
    const added = xboxDeviceSet(config, { add: { entity: "xbox99999999", name: "Bedroom Xbox" } });
    assert.equal(added.devices.length, 2);
    const removed = xboxDeviceSet(config, { remove: "xbox1a2b3c4d" });
    assert.deepEqual(removed, { devices: [] });
  });

  it("describes status plainly", () => {
    assert.match(xboxStatusText(null), /Not paired/);
    assert.match(xboxStatusText({ connected: true, on: true, host: "192.168.1.9" }), /Connected · On · 192\.168\.1\.9/);
    assert.match(xboxStatusText({ connected: false, on: false, host: "192.168.1.9", error: "" }), /Asleep or out of reach/);
  });

  it("words the pairing wait", () => {
    assert.match(xboxPairStateText("connecting", "Cinema Xbox"), /Cinema Xbox/);
    assert.match(xboxPairStateText("checking", ""), /Saving/);
    assert.equal(xboxPairStateText("paired", "Cinema Xbox"), "");
  });
});
