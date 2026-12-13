// The Sony Bravia model: tags, ids, the pre-shared key rules and the device set.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  isSonyEntry,
  makeSonyId,
  sonyDeviceSet,
  sonyIdOf,
  sonyPairStateText,
  sonyPskProblem,
  sonySpecs,
  sonyStatusText,
  validateSonyForm,
} from "../public/js/views/sony-model.js";

const entry = (id, token, name = "Den TV") => ({
  Device: {
    Name: name,
    AutoDetectedDevice: { Id: `melodious-sony-${id}` },
    Tokens: { Parameters: [{ Key: "{d}", Value: token }] },
  },
});

describe("sony-model", () => {
  it("recognizes Sony entries and reads their id from the {d} token", () => {
    const e = entry(39000200, "sony1a2b3c4d");
    assert.equal(isSonyEntry(e), true);
    assert.equal(isSonyEntry({ Device: { AutoDetectedDevice: { Id: "melodious-androidtv-1" } } }), false);
    assert.equal(sonyIdOf(e), "sony1a2b3c4d");
    assert.equal(sonyIdOf({ Device: {} }), "");
  });

  it("builds the device set: add replaces, remove drops", () => {
    const config = { deviceList: { DevicesWithFeatures: [entry(1, "sony11111111"), entry(2, "sony22222222", "Bedroom")] } };
    assert.deepEqual(sonySpecs(config).map((d) => d.entity), ["sony11111111", "sony22222222"]);
    const added = sonyDeviceSet(config, { add: { entity: "sony33333333", name: " Kitchen " } });
    assert.deepEqual(added.devices.map((d) => [d.entity, d.name]), [
      ["sony11111111", "Den TV"],
      ["sony22222222", "Bedroom"],
      ["sony33333333", "Kitchen"],
    ]);
    const replaced = sonyDeviceSet(config, { add: { entity: "sony11111111", name: "Den Renamed" } });
    assert.equal(replaced.devices.length, 2);
    assert.equal(replaced.devices[0].name, "Den Renamed");
    const removed = sonyDeviceSet(config, { remove: "sony11111111" });
    assert.deepEqual(removed.devices.map((d) => d.entity), ["sony22222222"]);
  });

  it("requires the pre-shared key when adding, allows blank when editing", () => {
    assert.match(sonyPskProblem(""), /pre-shared key/);
    assert.equal(sonyPskProblem("", { editing: true }), "");
    assert.equal(sonyPskProblem("mykey1"), "");
    assert.match(sonyPskProblem("has\ttab"), /tabs or control/);
    assert.match(sonyPskProblem("x".repeat(65)), /64 characters/);
  });

  it("validates the whole add form in field order", () => {
    const good = validateSonyForm({ name: "Den TV", host: "192.168.1.40", psk: "key1", mac: "aa-bb-cc-11-22-33" });
    assert.deepEqual(good.spec, { name: "Den TV", host: "192.168.1.40", mac: "AA:BB:CC:11:22:33", psk: "key1" });
    assert.equal(validateSonyForm({ name: "", host: "192.168.1.40", psk: "k" }).field, "name");
    assert.equal(validateSonyForm({ name: "T", host: "999.1.1.1", psk: "k" }).field, "host");
    assert.equal(validateSonyForm({ name: "T", host: "192.168.1.40", psk: "" }).field, "psk");
    assert.equal(validateSonyForm({ name: "T", host: "192.168.1.40", psk: "k", mac: "zz" }).field, "mac");
    const editing = validateSonyForm({ name: "T", host: "192.168.1.40", psk: "", editing: true });
    assert.equal(editing.spec.psk, "");
  });

  it("generates sony ids the writer accepts", () => {
    const used = new Set(["sony11111111"]);
    for (let i = 0; i < 20; i += 1) {
      const id = makeSonyId(used);
      assert.match(id, /^sony[0-9a-f]{8}$/);
      used.add(id);
    }
  });

  it("pairing copy names the pre-shared key step", () => {
    assert.match(sonyPairStateText("connecting", "Den"), /pre-shared key/);
    assert.match(sonyPairStateText("paired", "Den"), /Found Den/);
  });

  it("status text distinguishes on, standby and unreachable", () => {
    assert.match(
      sonyStatusText({ connected: true, power: "on", input: "HDMI1", volume: 30, host: "192.168.1.40" }),
      /On · HDMI1 · volume 30 · 192\.168\.1\.40/,
    );
    assert.match(sonyStatusText({ connected: true, power: "standby", host: "192.168.1.40" }), /In standby/);
    assert.match(
      sonyStatusText({ connected: false, host: "192.168.1.40", mac: "AA:BB:CC:11:22:33", error: "x" }),
      /off or unreachable.*Power On wakes it/,
    );
  });
});
