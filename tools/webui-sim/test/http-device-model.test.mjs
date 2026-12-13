import assert from "node:assert/strict";
import { test } from "node:test";
import { httpDeviceId, httpPowerButtons, isHttpDevice, newHttpDevice, updatedHttpDevices } from "../public/js/views/http-device-model.js";
import { isHaDevice, deviceDomainLabel } from "../public/js/views/remote-model.js";
import { touchScreenState } from "../public/js/views/ir-model.js";

test("a new plug has discrete power commands and no toggle", () => {
  const plug = newHttpDevice();
  assert.match(plug.entity, /^http[0-9a-f]+$/);
  assert.deepEqual(plug.commands.map((command) => command.name), ["PowerOn", "PowerOff"]);
  assert.ok(plug.commands.every((command) => command.method === "GET"));
});

test("HTTP is a managed device even when Home Assistant is absent", () => {
  const entry = {
    Device: {
      "Id-": 123,
      Transport: 64,
      AutoDetectedDevice: { Id: "melodious-http-123" },
      Tokens: { Parameters: [{ Key: "{d}", Value: "httpabc" }] },
    },
  };
  const device = { entry };
  assert.equal(httpDeviceId(device), "httpabc");
  assert.equal(isHttpDevice(device), true);
  assert.equal(isHaDevice(device), false);
  assert.equal(deviceDomainLabel(device), "HTTP Device");
  assert.equal(touchScreenState({ deviceList: { DevicesWithFeatures: [entry] } }, 123), "managed");
});

test("an edit preserves other devices and refuses a stale copy", () => {
  const original = newHttpDevice();
  const other = { entity: "http1234", name: "Lamp" };
  const edited = { ...original, name: "Subwoofer" };
  const devices = updatedHttpDevices([other], undefined, original);
  assert.deepEqual(updatedHttpDevices(devices, original, edited), [other, edited]);
  assert.throws(() => updatedHttpDevices([other], original, edited), /changed/);
  assert.throws(() => updatedHttpDevices([edited], original, edited), /changed/);
});

test("the HTTP remote sends discrete power commands even after reordering", () => {
  const device = {
    entry: { Device: { AutoDetectedDevice: { Id: "melodious-http-123" } } },
    commands: [{ name: "PowerOff" }, { name: "Preset" }, { name: "PowerOn" }],
  };
  const buttons = httpPowerButtons(device);
  assert.match(buttons, /data-cmd="2">Power On</);
  assert.match(buttons, /data-cmd="0">Power Off</);
  assert.equal(httpPowerButtons({ ...device, entry: {} }), "");
});
