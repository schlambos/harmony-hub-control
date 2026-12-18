// W7: the USB BLE dongle panel's pure helpers (ble-model.js) and the sim's
// /api/ble/* routes. 3.0 is Linux 6.18 only, so the helpers no longer gate
// on the kernel/feature flags; a dongle that is off or not answering yet
// still gets its own wording.
import { test } from "node:test";
import assert from "node:assert/strict";

import {
  bleSupported,
  bleStatusText,
  bleControlsEnabled,
  bleDeviceId,
  bleScanDevices,
  bleBonds,
} from "../public/js/views/ble-model.js";

test("bleSupported reads the /api/version feature list", () => {
  assert.equal(bleSupported(["activity-save", "ble-devices"]), true);
  assert.equal(bleSupported(["activity-save"]), false);
  assert.equal(bleSupported([]), false);
  assert.equal(bleSupported(undefined), false);
  assert.equal(bleSupported("ble-devices"), false);
});

test("the kernel/feature flags no longer gate the panel", () => {
  assert.equal(
    bleStatusText({ features: [], enable: { supported: false, enabled: false }, status: null }),
    "Turned off. The dongle stays unused until this is on and the hub restarts.",
  );
  assert.equal(
    bleControlsEnabled({ features: [], enable: { supported: false, enabled: true } }),
    true,
  );
});

test("an enabled, bound dongle reports hci1 and its bond count", () => {
  const state = {
    features: ["ble-devices"],
    enable: { supported: true, enabled: true },
    status: { bound: true, bonds: 2 },
  };
  assert.match(bleStatusText(state), /On hci1 and ready\. 2 bonded devices/);
  assert.equal(bleControlsEnabled(state), true);
});

test("turned off says so and disables scan/pair controls", () => {
  const state = {
    features: ["ble-devices"],
    enable: { supported: true, enabled: false },
    status: { bound: false, bonds: 0 },
  };
  assert.match(bleStatusText(state), /Turned off/);
  assert.equal(bleControlsEnabled(state), false);
});

test("bleDeviceId makes the Lua id (ble + lowercase hex) or null", () => {
  assert.equal(bleDeviceId("AA:BB:CC:DD:EE:FF"), "bleaabbccddeeff");
  assert.equal(bleDeviceId("22:33:44:55:66:77"), "ble223344556677");
  assert.equal(bleDeviceId("not-an-address"), null);
  assert.equal(bleDeviceId(""), null);
  assert.equal(bleDeviceId(null), null);
});

test("scan and bond payloads are defensively shaped", () => {
  const devices = bleScanDevices({
    devices: [
      { address: "22:33:44:55:66:77", addrType: 1, rssi: -42, name: "TV", uuids: ["1812"] },
      { address: 42, name: "bad" },
      { address: "AA:BB:CC:DD:EE:FF" },
    ],
  });
  assert.equal(devices.length, 2);
  assert.equal(devices[0].name, "TV");
  assert.equal(devices[1].rssi, null);
  const bonds = bleBonds({
    bonds: [{ address: "22:33:44:55:66:77", addrType: 1, secureConnections: true }],
  });
  assert.deepEqual(bonds, [
    { address: "22:33:44:55:66:77", addrType: 1, secureConnections: true },
  ]);
  assert.deepEqual(bleBonds(null), []);
  assert.deepEqual(bleScanDevices(null), []);
});
