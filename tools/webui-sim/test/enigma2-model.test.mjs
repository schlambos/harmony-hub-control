// The Enigma2 model: tags, ids, the device set, hostnames and ports.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  enigma2DeviceSet,
  enigma2IdOf,
  enigma2PairStateText,
  enigma2PortFor,
  enigma2Specs,
  enigma2StatusText,
  isEnigma2Entry,
  normalizeEnigma2Host,
} from "../public/js/views/enigma2-model.js";

const entry = (id, token, name = "Living room") => ({
  Device: {
    Name: name,
    AutoDetectedDevice: { Id: `melodious-enigma2-${id}` },
    Tokens: { Parameters: [{ Key: "{d}", Value: token }] },
  },
});

describe("enigma2-model", () => {
  it("recognizes Enigma2 entries and reads their id from the {d} token", () => {
    const e = entry(39000200, "enigma21a2b3c4d");
    assert.equal(isEnigma2Entry(e), true);
    assert.equal(isEnigma2Entry({ Device: { AutoDetectedDevice: { Id: "melodious-firetv-1" } } }), false);
    assert.equal(enigma2IdOf(e), "enigma21a2b3c4d");
    assert.equal(enigma2IdOf({ Device: {} }), "");
  });

  it("builds the device set: add replaces, remove drops", () => {
    const config = { deviceList: { DevicesWithFeatures: [entry(1, "enigma211111111"), entry(2, "enigma22222222", "Bedroom")] } };
    assert.deepEqual(enigma2Specs(config).map((d) => d.entity), ["enigma211111111", "enigma22222222"]);
    const added = enigma2DeviceSet(config, { add: { entity: "enigma233333333", name: " Kitchen " } });
    assert.deepEqual(added.devices.map((d) => [d.entity, d.name]), [
      ["enigma211111111", "Living room"],
      ["enigma22222222", "Bedroom"],
      ["enigma233333333", "Kitchen"],
    ]);
    const replaced = enigma2DeviceSet(config, { add: { entity: "enigma211111111", name: "Den Renamed" } });
    assert.equal(replaced.devices.length, 2);
    assert.equal(replaced.devices[1].name, "Den Renamed");
    const removed = enigma2DeviceSet(config, { remove: "enigma211111111" });
    assert.deepEqual(removed.devices.map((d) => d.entity), ["enigma22222222"]);
  });

  it("says the connection-test words while waiting, plainly", () => {
    assert.match(enigma2PairStateText("connecting", "Den"), /Testing the connection to Den/);
    assert.match(enigma2PairStateText("checking", ""), /Saving it on the hub/);
  });

  it("status text distinguishes connected, standby and unreachable", () => {
    assert.match(enigma2StatusText({ connected: true, on: true, power: "on", power_known: true, host: "dreambox.lan" }), /Connected · On · dreambox\.lan/);
    assert.match(enigma2StatusText({ connected: true, on: false, power: "standby", power_known: true, host: "h" }), /In standby/);
    assert.match(enigma2StatusText({ connected: false, host: "h", error: "x" }), /Not connected/);
    assert.match(enigma2StatusText(null), /Not paired/);
  });

  it("normalizes addresses and hostnames, rejecting junk", () => {
    assert.equal(normalizeEnigma2Host("192.168.1.40"), "192.168.1.40");
    assert.equal(normalizeEnigma2Host(" Dreambox.LAN "), "dreambox.lan");
    assert.equal(normalizeEnigma2Host("https://vu.local/web/"), "vu.local");
    assert.equal(normalizeEnigma2Host("http://192.168.1.9"), "192.168.1.9");
    assert.equal(normalizeEnigma2Host("not a host"), "");
    assert.equal(normalizeEnigma2Host("-bad.lan"), "");
    assert.equal(normalizeEnigma2Host("bad..lan"), "");
    assert.equal(normalizeEnigma2Host("host:80"), "");
    assert.equal(normalizeEnigma2Host(""), "");
  });

  it("defaults the port from HTTPS and swaps the usual pair", () => {
    assert.equal(enigma2PortFor(false, ""), 80);
    assert.equal(enigma2PortFor(true, ""), 443);
    assert.equal(enigma2PortFor(true, "80"), 443);
    assert.equal(enigma2PortFor(false, "443"), 80);
    assert.equal(enigma2PortFor(true, "8443"), 8443);
    assert.equal(enigma2PortFor(false, "8080"), 8080);
    assert.equal(enigma2PortFor(false, "0"), null);
    assert.equal(enigma2PortFor(false, "70000"), null);
    assert.equal(enigma2PortFor(false, "abc"), null);
  });
});
