import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  SAMSUNG_TAG,
  isSamsungDevice,
  isSamsungEntry,
  normalizeSamsungHost,
  normalizeSamsungMac,
  samsungIdOf,
  samsungPairStateText,
  samsungSendBlocker,
  samsungStatusText,
  validateSamsungForm,
} from "../public/js/views/samsung-model.js";

function sampleEntry() {
  return {
    Device: {
      "Id-": 39000060,
      Name: "Living Room Samsung",
      Manufacturer: "Melodious Plugin",
      Model: "LAN device",
      AutoDetectedDevice: {
        Id: "melodious-plugin-com.melodious.samsung:samsung0123abcd",
      },
      Tokens: {
        Parameters: [
          { Key: "{d}", Value: "samsung0123abcd" },
          { Key: "{pluginRevision}", Value: "rev-1" },
        ],
      },
    },
  };
}

describe("samsung-model", () => {
  it("recognises the plugin tag and reads the {d} token", () => {
    const entry = sampleEntry();
    assert.equal(SAMSUNG_TAG, "melodious-plugin-com.melodious.samsung");
    assert.equal(isSamsungEntry(entry), true);
    assert.equal(isSamsungDevice({ entry }), true);
    assert.equal(isSamsungDevice({ entry: { Device: { AutoDetectedDevice: { Id: "melodious-webos-1" } } } }), false);
    assert.equal(samsungIdOf(entry), "samsung0123abcd");
  });

  it("validates host and MAC like the other network TVs", () => {
    assert.equal(normalizeSamsungHost("192.168.1.40"), "192.168.1.40");
    assert.equal(normalizeSamsungHost("999.1.1.1"), null);
    assert.equal(normalizeSamsungHost(""), null);
    assert.deepEqual(normalizeSamsungMac(""), { mac: "" });
    assert.deepEqual(normalizeSamsungMac("aa-bb-cc-11-22-33"), { mac: "AA:BB:CC:11:22:33" });
    assert.ok(normalizeSamsungMac("zz").error);
    assert.ok(normalizeSamsungMac("FF:FF:FF:FF:FF:FF").error);
  });

  it("validates the add form", () => {
    assert.deepEqual(
      validateSamsungForm({ name: "TV", host: "192.168.1.40", mac: "" }).spec,
      { name: "TV", host: "192.168.1.40", mac: "" },
    );
    assert.equal(validateSamsungForm({ name: "", host: "192.168.1.40" }).field, "name");
    assert.equal(validateSamsungForm({ name: "TV", host: "nope" }).field, "host");
    assert.equal(validateSamsungForm({ name: "TV", host: "192.168.1.40", mac: "nope" }).field, "mac");
  });

  it("describes both Allow prompts and status", () => {
    assert.match(samsungPairStateText("prompt_ip", "TV"), /press Allow/);
    assert.match(samsungPairStateText("prompt_ws", "TV"), /press Allow/);
    assert.match(samsungPairStateText("paired", "TV"), /Paired/);
    assert.match(samsungStatusText({ paired: true, connected: true, volume: 20, muted: false, host: "192.168.1.40" }), /Volume 20/);
    assert.match(samsungStatusText({ paired: false, host: "192.168.1.40" }), /Unpaired/);
    assert.match(samsungStatusText({ paired: true, ipPaired: false, connected: true, volume: -1, host: "h" }), /no IP Control/);
  });

  it("blocks sends to an off TV except power commands", () => {
    const off = { paired: true, connected: false, power: "standby" };
    assert.match(samsungSendBlocker(off, "volumeup"), /standby/);
    assert.equal(samsungSendBlocker(off, "poweron"), "");
    assert.equal(samsungSendBlocker({ paired: true, connected: true }, "select"), "");
  });
});
