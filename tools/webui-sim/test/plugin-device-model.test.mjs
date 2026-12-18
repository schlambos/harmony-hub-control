import { describe, it } from "node:test";
import assert from "node:assert/strict";

import { pluginIdentity, pluginOutcomeText } from "../public/js/views/plugin-device-model.js";
import * as hub from "../public/js/state.js";

function entry() {
  return {
    Device: {
      "Id-": 42,
      Name: "Subwoofer",
      Transport: 64,
      AutoDetectedDevice: { Id: "melodious-plugin-com.melodious.http:plug1" },
      Tokens: { Parameters: [
        { Key: "{d}", Value: "plug1" },
        { Key: "{pluginRevision}", Value: "r1" },
      ] },
    },
    Commands: [{ Name: "Power On", TransportType: 64, Parameters: [{ Key: "{pluginMode}", Value: "once" }] }],
  };
}

describe("generic plugin device model", () => {
  it("reads identity from raw entries and view devices", () => {
    const raw = entry();
    const expected = { pluginId: "com.melodious.http", deviceId: "plug1", revision: "r1" };
    assert.deepEqual(pluginIdentity(raw), expected);
    assert.deepEqual(pluginIdentity(raw.Device), expected);
    assert.deepEqual(pluginIdentity({ entry: raw }), expected);
    assert.equal(pluginIdentity({ Device: { AutoDetectedDevice: { Id: "melodious-ha-1" } } }), null);
  });

  it("marks generic plugin devices and preserves their command mode", () => {
    hub.state.config = { deviceList: { DevicesWithFeatures: [entry()] } };
    const [device] = hub.devices();
    assert.equal(device.isPlugin, true);
    assert.equal(device.pluginId, "com.melodious.http");
    assert.equal(device.pluginDeviceId, "plug1");
    assert.equal(device.pluginRevision, "r1");
    assert.equal(device.isNetwork, false);
    assert.equal(device.commands[0].pluginMode, "once");
    assert.equal(device.commands[0].network, true);
  });

  it("formats the final HTTP outcome without inventing state", () => {
    const identity = pluginIdentity(entry());
    const health = { workers: [{
      id: "com.melodious.http", health: "ready",
      devices: [{ id: "plug1", settingsRevision: "r1", outcome: "observed", stale: false,
        state: { reachable: true, error: "cmd1: HTTP 204; success" } }],
    }] };
    assert.equal(pluginOutcomeText(health, identity), "cmd1: HTTP 204; success");
    health.workers[0].devices[0].state = { reachable: false, error: "poweron: HTTP 0; failed (Connection failed.)" };
    assert.equal(pluginOutcomeText(health, identity),
      "poweron: HTTP 0; failed (Connection failed.) · not reachable");
    health.workers[0].devices[0].stale = true;
    assert.equal(pluginOutcomeText(health, identity), "last result is stale");
    assert.equal(pluginOutcomeText({ workers: [] }, identity), "status unavailable");
  });
});
