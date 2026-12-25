import { describe, it } from "node:test";
import assert from "node:assert/strict";

import {
  isWolEntry,
  makeWolId,
  WOL_TAG,
  validateWolForm,
  wolConfigOf,
  wolDeviceSet,
  wolIdOf,
} from "../public/js/views/wol-model.js";
import { validateDeviceSettings } from "../public/js/views/device-settings-model.js";
import { touchScreenState } from "../public/js/views/ir-model.js";
import { deviceDomainLabel, fixItDevices, isHaDevice, isOneShotCommand } from "../public/js/views/remote-model.js";
import { resolveSkinPowerAction } from "../public/js/views/control-power.js";

describe("Wake on LAN form validation", () => {
  it("accepts colon, dash, and bare 12-hex MAC formats and normalizes to uppercase colon form", () => {
    for (const [input, mac] of [
      ["aa:bb:cc:11:22:33", "AA:BB:CC:11:22:33"],
      ["  aa-bb-cc-11-22-33  ", "AA:BB:CC:11:22:33"],
      ["aabbcc112233", "AA:BB:CC:11:22:33"],
    ]) {
      const res = validateWolForm({ name: "Living Room PC", mac: input });
      assert.deepEqual(res, { spec: { name: "Living Room PC", mac } });
    }
  });

  it("refuses an invalid MAC before the target can be saved", () => {
    for (const bad of [
      "",
      "   ",
      "00:00:00:00:00:00",
      "FF:FF:FF:FF:FF:FF",
      "AA:BB:CC:11:22",
      "AA:BB:CC:11:22:33:44",
      "AA:BB:CC:11:22:GG",
      "AA:BB-CC:11:22:33",
      "AA:BB:CC:11:22:33; id",
      "$(touch /tmp/pwn)",
    ]) {
      const res = validateWolForm({ name: "PC", mac: bad });
      assert.equal(res.field, "mac", `expected mac error for ${JSON.stringify(bad)}`);
      assert.ok(res.error, `expected error for MAC ${JSON.stringify(bad)}`);
    }
  });

  it("requires a plain device name", () => {
    assert.equal(validateWolForm({ name: "", mac: "AA:BB:CC:11:22:33" }).field, "name");
    assert.equal(validateWolForm({ name: 'Bad "name"', mac: "AA:BB:CC:11:22:33" }).field, "name");
  });
});

describe("Wake on LAN device model integration", () => {
  const entry = {
    Device: {
      "Id-": 39000020,
      Name: "Living Room PC",
      Manufacturer: "Melodious",
      Model: "Wake on LAN",
      DeviceType: 44,
      DeviceTypeDisplayName: "Home Appliance",
      Transport: 64,
      AutoDetectedDevice: { Id: `${WOL_TAG}39000020` },
      Tokens: {
        Parameters: [
          { Key: "{d}", Value: "wol1a2b3c4d" },
          { Key: "{mac}", Value: "AA:BB:CC:11:22:33" },
        ],
      },
    },
    Commands: [{ Name: "Wake", "Id-": 39000021, TransportType: 64 }],
    DeviceFeatures: [
      {
        __type: "PowerFeature",
        PowerTypeId: 1,
        PowerOnActions: [{ __type: "IRPressAction", IRCommandName: "Wake" }],
        PowerOffActions: [],
        PowerToggleActions: [],
        PowerOnDelay: 0,
        IsPowerAlwaysOn: false,
        IsPoweredOnBetweenActivities: false,
      },
    ],
  };

  it("identifies Wake on LAN targets distinctly from Home Assistant devices", () => {
    assert.equal(isWolEntry(entry), true);
    assert.equal(wolIdOf(entry), "wol1a2b3c4d");
    assert.equal(isHaDevice({ entry, transport: 64 }), false);
    assert.equal(deviceDomainLabel({ entry, name: "Living Room PC", commands: [{ name: "Wake" }] }), "Wake on LAN");
    assert.equal(isOneShotCommand("Wake"), true);

    const cfg = wolConfigOf(entry);
    assert.equal(cfg.entity, "wol1a2b3c4d");
    assert.equal(cfg.name, "Living Room PC");
    assert.equal(cfg.mac, "AA:BB:CC:11:22:33");
  });

  it("marks Touch screen as managed, allows wake-only device settings, and wires Fix It", () => {
    const config = { deviceList: { DevicesWithFeatures: [entry] }, mapList: { ButtonMaps: [] } };
    assert.equal(touchScreenState(config, "39000020"), "managed");

    const errs = validateDeviceSettings(
      {
        interKeyDelayMs: 0,
        interDeviceDelayMs: 0,
        repeats: 0,
        power: { type: "discrete", on: "Wake", off: "", toggle: "", delayMs: 0, alwaysOn: false, onBetweenActivities: false },
      },
      ["Wake"],
      { wakeOnly: true },
    );
    assert.deepEqual(errs, []);

    const skinPower = resolveSkinPowerAction({
      mode: "devices",
      selectedDeviceId: "39000020",
      deviceCommands: [{ name: "Wake", functionId: 0 }],
      deviceEntry: entry,
    });
    assert.deepEqual(skinPower, {
      kind: "device-power",
      deviceId: "39000020",
      command: "Wake",
      functionId: 0,
    });

    const fixes = fixItDevices(
      { "Id-": 500, Name: "Watch TV", Roles: [{ "DeviceId-": 39000020, __type: "PowerOnlyActivityRole", PowerOnOrder: 1 }] },
      [{ id: "39000020", name: "Living Room PC", entry, commands: [{ name: "Wake", functionId: 0 }], inputs: [] }],
    );
    assert.equal(fixes.length, 1);
    assert.equal(fixes[0].powerOn?.name, "Wake");
  });

  it("builds add/edit/remove device sets with stable ids", () => {
    const config = { deviceList: { DevicesWithFeatures: [entry] } };
    const edited = wolDeviceSet(config, {
      add: {
        entity: "wol1a2b3c4d",
        name: "Desk PC",
        mac: "11:22:33:44:55:66",
      },
    });
    assert.equal(edited.devices.length, 1);
    assert.equal(edited.devices[0].name, "Desk PC");
    assert.equal(edited.devices[0].mac, "11:22:33:44:55:66");

    const removed = wolDeviceSet(config, { remove: "wol1a2b3c4d" });
    assert.deepEqual(removed, { devices: [] });

    const freshId = makeWolId(new Set(["wol1a2b3c4d"]));
    assert.match(freshId, /^wol[0-9a-f]{8}$/);
  });
});
