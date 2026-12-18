import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  ROKU_TAG,
  isRokuDevice,
  isRokuEntry,
  makeRokuId,
  normalizeRokuHost,
  normalizeRokuMac,
  rokuAppsFromRoku,
  rokuConfigOf,
  rokuDeviceSet,
  rokuIdOf,
  rokuPairStateText,
  rokuSendBlocker,
  rokuSpecs,
  rokuStatusText,
  validateRokuForm,
} from "../public/js/views/roku-model.js";
import { deviceDomainLabel, isHaDevice } from "../public/js/views/remote-model.js";
import { deviceBadge } from "../public/js/views/device-settings-model.js";

function sampleEntry({ id = 39000060, entity = "roku1a2b3c4d", name = "Living Room Roku" } = {}) {
  return {
    Device: {
      "Id-": id,
      Name: name,
      Manufacturer: "Roku",
      Model: "Roku",
      DeviceType: 1,
      DeviceTypeDisplayName: "Television",
      Transport: 64,
      AutoDetectedDevice: { Id: `${ROKU_TAG}${id}` },
      Tokens: {
        Parameters: [{ Key: "{d}", Value: entity }],
      },
    },
    Commands: [{ Name: "PowerOn" }, { Name: "Home" }],
    DeviceFeatures: [],
  };
}

describe("roku-model", () => {
  it("recognizes Melodious Roku entries and keeps them distinct from HA devices", () => {
    const entry = sampleEntry();
    const device = { id: "39000060", name: "Living Room Roku", transport: 64, entry };
    assert.equal(isRokuEntry(entry), true);
    assert.equal(isRokuDevice(device), true);
    assert.equal(rokuIdOf(device), "roku1a2b3c4d");
    assert.equal(isHaDevice(device), false);
    assert.equal(deviceDomainLabel(device), "Roku");
    assert.deepEqual(rokuConfigOf(entry), { entity: "roku1a2b3c4d", name: "Living Room Roku" });
    assert.deepEqual(deviceBadge({ isRoku: true }), { cls: "badge-network", label: "Roku" });
    assert.equal(isRokuEntry({ Device: { AutoDetectedDevice: { Id: "melodious-webos-1" } } }), false);
  });

  it("normalizes hosts, MACs and names", () => {
    assert.equal(normalizeRokuHost(" 192.168.1.40 "), "192.168.1.40");
    assert.equal(normalizeRokuHost("192.168.1.256"), null);
    assert.equal(normalizeRokuHost("roku.local"), null);
    assert.deepEqual(normalizeRokuMac("aa-bb-cc-dd-ee-ff"), { mac: "AA:BB:CC:DD:EE:FF" });
    assert.deepEqual(normalizeRokuMac(""), { mac: "" });
    assert.equal(normalizeRokuMac("aa:bb").error.includes("MAC address"), true);
    const good = validateRokuForm({ name: "Den Roku", host: "192.168.1.40", mac: "" });
    assert.equal(good.error, undefined);
    assert.deepEqual(good.spec, { name: "Den Roku", host: "192.168.1.40", mac: "" });
    assert.equal(validateRokuForm({ name: "", host: "192.168.1.40" }).field, "name");
    assert.equal(validateRokuForm({ name: "Roku", host: "nope" }).field, "host");
    assert.equal(validateRokuForm({ name: "Roku", host: "192.168.1.40", mac: "zz" }).field, "mac");
  });

  it("makes fresh roku ids", () => {
    const id = makeRokuId(new Set(["roku00000000"]));
    assert.match(id, /^roku[0-9a-f]{8}$/);
    assert.notEqual(id, "roku00000000");
  });

  it("maps worker apps to commit specs, dropping junk and duplicates", () => {
    const apps = rokuAppsFromRoku({
      apps: [
        { id: "12", title: "Netflix", command: "App Netflix" },
        { id: "99988", title: "YouTube", command: "App YouTube" },
        { id: "12", title: "Netflix again", command: "App Netflix" },
        { id: "", title: "No id", command: "App NoId" },
        { id: "5", title: "Bad", command: "Launch5" },
      ],
    });
    assert.deepEqual(apps, [
      { name: "App Netflix", id: "12" },
      { name: "App YouTube", id: "99988" },
    ]);
  });

  it("builds the whole device set for a commit", () => {
    const config = { deviceList: { DevicesWithFeatures: [sampleEntry(), { Device: { Name: "Other", AutoDetectedDevice: { Id: "x" } } }] } };
    assert.deepEqual(rokuSpecs(config), [{ entity: "roku1a2b3c4d", name: "Living Room Roku" }]);
    const added = rokuDeviceSet(config, {
      add: { entity: "roku9999aaaa", name: "Den Roku", host: "192.168.1.41", apps: [{ name: "App Netflix", id: "12" }] },
    });
    assert.equal(added.devices.length, 2);
    assert.deepEqual(added.devices[1], {
      entity: "roku9999aaaa", name: "Den Roku", host: "192.168.1.41",
      apps: [{ name: "App Netflix", id: "12" }],
    });
    const removed = rokuDeviceSet(config, { remove: "roku1a2b3c4d" });
    assert.deepEqual(removed.devices, []);
  });

  it("blocks sends to a sleeping Roku except power", () => {
    const down = { connected: false };
    assert.equal(rokuSendBlocker(down, "Home"), "the Roku is off or unreachable");
    assert.equal(rokuSendBlocker(down, "PowerOn"), "");
    assert.equal(rokuSendBlocker(down, "PowerOff"), "");
    assert.equal(rokuSendBlocker({ connected: true }, "Home"), "");
    assert.equal(rokuSendBlocker(null, "Home"), "");
  });

  it("summarizes status and pair states in plain words", () => {
    assert.match(rokuStatusText({ connected: true, app: "Netflix", host: "192.168.1.40" }), /Connected · Netflix/);
    assert.match(rokuStatusText({ connected: false, host: "192.168.1.40", mac: "AA:BB:CC:DD:EE:FF" }), /wakes it over the network/);
    assert.match(rokuStatusText(null, null), /MAC address/);
    assert.equal(rokuPairStateText("connecting", "Den Roku"), "Checking Den Roku…");
    assert.equal(rokuPairStateText("paired", "Den Roku"), "Found Den Roku.");
    assert.equal(rokuPairStateText("failed", "Den Roku"), "Could not reach Den Roku.");
  });
});
