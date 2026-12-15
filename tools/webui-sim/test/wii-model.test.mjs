import { describe, it } from "node:test";
import assert from "node:assert/strict";

import {
  isWiiEntry,
  makeWiiId,
  normalizeMac,
  WII_TAG,
  wiiConfigOf,
  wiiDeviceSet,
  wiiIdOf,
  validateWiiForm,
} from "../public/js/views/wii-model.js";
import { validateDeviceSettings } from "../public/js/views/device-settings-model.js";
import { touchScreenState } from "../public/js/views/ir-model.js";
import { deviceDomainLabel, isHaDevice } from "../public/js/views/remote-model.js";
import { resolveSkinPowerAction } from "../public/js/views/control-power.js";

const WII_MAC = "00:22:4C:D5:E8:01";

describe("Wii Bluetooth MAC validation", () => {
  it("accepts colon, dash, and bare 12-hex MAC formats and normalizes to uppercase colon form", () => {
    assert.equal(normalizeMac("00:22:4c:d5:e8:01").mac, WII_MAC);
    assert.equal(normalizeMac("  00-22-4c-d5-e8-01  ").mac, WII_MAC);
    assert.equal(normalizeMac("00224cd5e801").mac, WII_MAC);
  });

  it("rejects invalid, empty, broadcast, all-zero, and injection MAC strings", () => {
    for (const bad of [
      "",
      "   ",
      "00:00:00:00:00:00",
      "FF:FF:FF:FF:FF:FF",
      "00:22:4C:D5:E8",
      "00:22:4C:D5:E8:01:02",
      "00:22:4C:D5:E8:GG",
      "00:22-4C:D5:E8:01",
      "00:22:4C:D5:E8:01; id",
      "$(touch /tmp/pwn)",
      "AA:BB:CC:DD:EE:FF\nrm -rf /",
    ]) {
      const res = normalizeMac(bad);
      assert.ok(res.error, `expected error for MAC ${JSON.stringify(bad)}`);
    }
  });

  it("validates the complete form", () => {
    const ok = validateWiiForm({ name: "Nintendo Wii", wiiMac: "00-22-4c-d5-e8-01" });
    assert.deepEqual(ok, { spec: { name: "Nintendo Wii", wiiMac: WII_MAC } });

    const noName = validateWiiForm({ name: "", wiiMac: WII_MAC });
    assert.equal(noName.field, "name");

    const noMac = validateWiiForm({ name: "Wii", wiiMac: "" });
    assert.equal(noMac.field, "wiiMac");
  });
});

describe("Wii power device model integration", () => {
  const entry = {
    Device: {
      "Id-": 39100010,
      Name: "Nintendo Wii",
      Manufacturer: "Nintendo",
      Model: "Wii",
      DeviceType: 23,
      DeviceTypeDisplayName: "GameConsole",
      Transport: 64,
      AutoDetectedDevice: { Id: `${WII_TAG}39100010` },
      Tokens: {
        Parameters: [
          { Key: "{d}", Value: "wii1a2b3c4d" },
          { Key: "{wmac}", Value: WII_MAC },
        ],
      },
    },
    Commands: [
      { Name: "PowerOn", "Id-": 39100011, TransportType: 64 },
      { Name: "PowerOff", "Id-": 39100012, TransportType: 64 },
      { Name: "PowerToggle", "Id-": 39100013, TransportType: 64 },
    ],
    DeviceFeatures: [
      {
        __type: "PowerFeature",
        PowerTypeId: 1,
        PowerOnActions: [{ __type: "IRPressAction", IRCommandName: "PowerOn" }],
        PowerOffActions: [{ __type: "IRPressAction", IRCommandName: "PowerOff" }],
        PowerToggleActions: [],
        PowerOnDelay: 0,
        IsPowerAlwaysOn: false,
        IsPoweredOnBetweenActivities: false,
      },
    ],
  };

  it("identifies Wii power devices distinctly from Home Assistant devices", () => {
    assert.equal(isWiiEntry(entry), true);
    assert.equal(wiiIdOf(entry), "wii1a2b3c4d");
    assert.equal(isHaDevice({ entry, transport: 64 }), false);
    assert.equal(
      deviceDomainLabel({ entry, name: "Nintendo Wii", commands: [{ name: "PowerOn" }] }),
      "Wii Power",
    );

    const cfg = wiiConfigOf(entry);
    assert.equal(cfg.entity, "wii1a2b3c4d");
    assert.equal(cfg.wiiMac, WII_MAC);
    assert.equal(cfg.name, "Nintendo Wii");
  });

  it("marks Touch screen as managed and resolves the header power button", () => {
    const config = { deviceList: { DevicesWithFeatures: [entry] }, mapList: { ButtonMaps: [] } };
    assert.equal(touchScreenState(config, "39100010"), "managed");

    const errs = validateDeviceSettings(
      {
        interKeyDelayMs: 0,
        interDeviceDelayMs: 0,
        repeats: 0,
        power: { type: "discrete", on: "PowerOn", off: "PowerOff", toggle: "", delayMs: 0, alwaysOn: false, onBetweenActivities: false },
      },
      ["PowerOn", "PowerOff", "PowerToggle"],
    );
    assert.deepEqual(errs, []);

    const skinPower = resolveSkinPowerAction({
      mode: "devices",
      selectedDeviceId: "39100010",
      deviceCommands: [
        { name: "PowerOn", functionId: 0 },
        { name: "PowerOff", functionId: 0 },
        { name: "PowerToggle", functionId: 0 },
      ],
      deviceEntry: entry,
    });
    assert.equal(skinPower.kind, "device-power");
    assert.equal(skinPower.deviceId, "39100010");
  });

  it("builds add/edit/remove device sets with stable ids", () => {
    const config = { deviceList: { DevicesWithFeatures: [entry] } };
    const edited = wiiDeviceSet(config, {
      add: { entity: "wii1a2b3c4d", name: "Basement Wii", wiiMac: WII_MAC },
    });
    assert.equal(edited.devices.length, 1);
    assert.equal(edited.devices[0].name, "Basement Wii");

    const removed = wiiDeviceSet(config, { remove: "wii1a2b3c4d" });
    assert.deepEqual(removed, { devices: [] });

    const freshId = makeWiiId(new Set(["wii1a2b3c4d"]));
    assert.match(freshId, /^wii[0-9a-f]{8}$/);
  });
});
