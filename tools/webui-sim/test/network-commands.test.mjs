// #324: a stock IP device (a Roku tied to the hub over TCP/IP for years) must
// read as a network device, not IR. Device.Transport and each command's
// TransportType are the same bitmask (1 IR, 32 Bluetooth, 64 IP); the network
// control can sit on the commands alone. Its network commands can't be edited
// as IR codes (an edit would store them as IR), and nothing else flips.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { deviceBadge } from "../public/js/views/device-settings-model.js";
import { devices, state } from "../public/js/state.js";

const command = (name, extra = {}) => ({ Name: name, "FunctionId-": 1, ...extra });
const entry = (id, device, commands) => ({
  Device: { "Id-": id, Name: `Device ${id}`, ControlPort: 7, ...device },
  Commands: commands,
  DeviceFeatures: [],
});
const ip = (name) => command(name, { TransportType: 64, ProtocolId: 77, Parameters: [{ Key: "{c}", Value: name }] });

const FIXTURE = [
  entry(1, { Name: "Roku 4", Manufacturer: "Roku", Transport: 64 }, [ip("Home"), ip("Select")]),
  entry(2, { Name: "Roku 4 (commands)", Manufacturer: "Roku", Transport: 1 }, [ip("Home"), ip("Back")]),
  entry(3, { Name: "Roku 4 (no Transport)", Manufacturer: "Roku" }, [ip("Home")]),
  entry(4, { Name: "Sony TV", Manufacturer: "Sony", Transport: 65 }, [ip("PowerOn"), command("Mute", { TransportType: 1 })]),
  entry(5, { Name: "Amp", Manufacturer: "Denon", Transport: 1 }, [command("PowerOn", { TransportType: 1 }), command("Mute")]),
  entry(6, { Name: "Old Amp", Manufacturer: "Denon" }, [command("PowerOn")]),
  entry(7, { Name: "Shield", Manufacturer: "NVIDIA", Transport: 32 }, [command("Home", { TransportType: 32 })]),
  entry(8, { Name: "Lamp", Manufacturer: "Philips", Transport: 64, AutoDetectedDevice: { Id: "melodious-ha-8" } }, [ip("Toggle")]),
  entry(9, { Name: "Den TV", Transport: 64, AutoDetectedDevice: { Id: "melodious-androidtv-9" } }, [ip("PowerOn")]),
  entry(10, { Name: "Laptop", Transport: 64, AutoDetectedDevice: { Id: "melodious-bt-10" } }, [ip("Enter")]),
];

function load(list) {
  state.config = { deviceList: { DevicesWithFeatures: list } };
  return Object.fromEntries(devices().map((d) => [d.name, d]));
}

describe("network commands (#324)", () => {
  const d = load(FIXTURE);
  const badge = (name) => deviceBadge(d[name]).label;

  it("reads a Roku over TCP/IP as a network device, by its Transport or its commands", () => {
    assert.equal(badge("Roku 4"), "Network");
    assert.equal(badge("Roku 4 (commands)"), "Network");
    assert.equal(badge("Roku 4 (no Transport)"), "Network");
    assert.equal(d["Roku 4 (commands)"].isNetwork, true);
  });

  it("marks each network command, and only those", () => {
    assert.deepEqual(d["Roku 4"].commands.map((c) => c.network), [true, true]);
    assert.deepEqual(d["Sony TV"].commands.map((c) => c.network), [true, false]);
    assert.deepEqual(d.Amp.commands.map((c) => c.network), [false, false]);
    assert.deepEqual(d.Shield.commands.map((c) => c.network), [false]);
  });

  it("flips no other device's badge", () => {
    assert.deepEqual(
      Object.fromEntries(["Sony TV", "Amp", "Old Amp", "Shield", "Lamp", "Den TV", "Laptop"].map((n) => [n, badge(n)])),
      {
        "Sony TV": "Network", Amp: "IR", "Old Amp": "IR", Shield: "Bluetooth",
        Lamp: "Home Assistant", "Den TV": "Network", Laptop: "Bluetooth",
      },
    );
    assert.equal(d.Lamp.isNetwork, false, "Home Assistant stays Home Assistant's");
    assert.equal(d.Laptop.isNetwork, false, "the hub's Bluetooth targets keep their own badge");
  });

  it("keeps a network device's transport through load, save and reload", () => {
    // Save is the hub writing the same DeviceList back (device settings touch
    // neither Transport nor the commands; codexactivity-ir-output-test.lua
    // checks the hub side). Reload reads it again from JSON.
    const saved = JSON.parse(JSON.stringify(FIXTURE));
    const again = load(saved);
    for (const name of ["Roku 4", "Roku 4 (commands)", "Roku 4 (no Transport)", "Sony TV"]) {
      assert.equal(deviceBadge(again[name]).label, "Network", name);
      assert.deepEqual(again[name].commands.map((c) => c.network), d[name].commands.map((c) => c.network), name);
    }
    assert.equal(saved[0].Commands[0].TransportType, 64);
    assert.deepEqual(saved[0].Commands[0].Parameters, [{ Key: "{c}", Value: "Home" }]);
  });
});
