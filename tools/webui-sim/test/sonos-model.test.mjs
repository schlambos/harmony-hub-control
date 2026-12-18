import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import {
  SONOS_TAG,
  isSonosDevice,
  isSonosEntry,
  makeSonosId,
  normalizeSonosHost,
  sonosConfigOf,
  sonosDeviceSet,
  sonosFavouritesFromSpeaker,
  sonosIdOf,
  sonosInputsText,
  sonosPairStateText,
  sonosSendBlocker,
  sonosSpecs,
  sonosStatusText,
  validateSonosForm,
} from "../public/js/views/sonos-model.js";
import { deviceDomainLabel, isHaDevice } from "../public/js/views/remote-model.js";
import { deviceBadge } from "../public/js/views/device-settings-model.js";

function sampleEntry({ id = 39000060, entity = "sonos1a2b3c4d", name = "Kitchen Sonos" } = {}) {
  return {
    Device: {
      "Id-": id,
      Name: name,
      Manufacturer: "Sonos",
      Model: "Sonos speaker",
      DeviceType: 44,
      DeviceTypeDisplayName: "Speaker",
      Transport: 64,
      AutoDetectedDevice: { Id: `${SONOS_TAG}${id}` },
      Tokens: {
        Parameters: [{ Key: "{d}", Value: entity }],
      },
    },
    Commands: [{ Name: "Play" }, { Name: "Pause" }],
    DeviceFeatures: [],
  };
}

describe("sonos-model", () => {
  it("declares no power control and keeps Play and Stop as ordinary commands", () => {
    const manifest = JSON.parse(readFileSync(
      new URL("../../../payload/plugins/com.melodious.sonos/manifest.json", import.meta.url),
      "utf8",
    ));
    const speaker = manifest.types.find((type) => type.id === "speaker");
    assert.deepEqual(speaker.power, { mode: "none" });
    const commands = speaker.commands.map((command) => command.id);
    assert.ok(commands.includes("play") && commands.includes("stop"));
    assert.equal(speaker.power.on, undefined);
    assert.equal(speaker.power.off, undefined);
  });

  it("recognizes Melodious Sonos entries and keeps them distinct from HA devices", () => {
    const entry = sampleEntry();
    const device = { id: "39000060", name: "Kitchen Sonos", transport: 64, entry };
    assert.equal(isSonosEntry(entry), true);
    assert.equal(isSonosDevice(device), true);
    assert.equal(sonosIdOf(device), "sonos1a2b3c4d");
    assert.equal(isHaDevice(device), false);
    assert.equal(deviceDomainLabel(device), "Sonos speaker");
    assert.deepEqual(sonosConfigOf(entry), { entity: "sonos1a2b3c4d", name: "Kitchen Sonos" });
    assert.deepEqual(deviceBadge({ isSonosSpeaker: true }), { cls: "badge-network", label: "Sonos" });
    assert.equal(isSonosEntry({ Device: { AutoDetectedDevice: { Id: "melodious-webos-1" } } }), false);
  });

  it("normalizes hosts and names", () => {
    assert.equal(normalizeSonosHost(" 192.168.1.40 "), "192.168.1.40");
    assert.equal(normalizeSonosHost("192.168.1.256"), null);
    assert.equal(normalizeSonosHost("sonos.local"), null);
    const good = validateSonosForm({ name: "Kitchen Sonos", host: "192.168.1.40" });
    assert.equal(good.error, undefined);
    assert.deepEqual(good.spec, { name: "Kitchen Sonos", host: "192.168.1.40" });
    assert.equal(validateSonosForm({ name: "", host: "192.168.1.40" }).field, "name");
    assert.equal(validateSonosForm({ name: "Kitchen", host: "nope" }).field, "host");
  });

  it("makes fresh sonos ids", () => {
    const id = makeSonosId(new Set(["sonos00000000"]));
    assert.match(id, /^sonos[0-9a-f]{8}$/);
    assert.notEqual(id, "sonos00000000");
  });

  it("maps worker favourites to commit specs, dropping junk and duplicates", () => {
    const favs = sonosFavouritesFromSpeaker({
      favourites: [
        { id: "1", title: "BBC Radio 2", command: "Favourite BBC Radio 2" },
        { id: "2", title: "Morning Playlist", command: "Favourite Morning Playlist" },
        { id: "1", title: "BBC again", command: "Favourite BBC Radio 2" },
        { id: "", title: "No id", command: "Favourite NoId" },
        { id: "5", title: "Bad", command: "Play5" },
      ],
    });
    assert.deepEqual(favs, [
      { name: "Favourite BBC Radio 2", id: "1" },
      { name: "Favourite Morning Playlist", id: "2" },
    ]);
  });

  it("builds the whole device set for a commit", () => {
    const config = { deviceList: { DevicesWithFeatures: [sampleEntry(), { Device: { Name: "Other", AutoDetectedDevice: { Id: "x" } } }] } };
    assert.deepEqual(sonosSpecs(config), [{ entity: "sonos1a2b3c4d", name: "Kitchen Sonos" }]);
    const added = sonosDeviceSet(config, {
      add: { entity: "sonos9999aaaa", name: "Hall Sonos", host: "192.168.1.41", favourites: [{ name: "Favourite BBC Radio 2", id: "1" }] },
    });
    assert.equal(added.devices.length, 2);
    assert.deepEqual(added.devices[1], {
      entity: "sonos9999aaaa", name: "Hall Sonos", host: "192.168.1.41",
      favourites: [{ name: "Favourite BBC Radio 2", id: "1" }],
    });
    const removed = sonosDeviceSet(config, { remove: "sonos1a2b3c4d" });
    assert.deepEqual(removed.devices, []);
  });

  it("blocks sends to a speaker that isn't answering", () => {
    const down = { connected: false };
    assert.equal(sonosSendBlocker(down, "Play"), "the speaker isn't answering");
    assert.equal(sonosSendBlocker({ connected: true }, "Play"), "");
    assert.equal(sonosSendBlocker(null, "Play"), "");
  });

  it("summarizes inputs, status and pair states in plain words", () => {
    assert.equal(sonosInputsText({ hasLineIn: true, hasTv: true }), "Line-In, TV");
    assert.equal(sonosInputsText({ hasLineIn: false, hasTv: false }), "");
    assert.match(
      sonosStatusText({ connected: true, power: "on", volume: 25, muted: false, grouped: true, host: "192.168.1.40" }),
      /Playing · volume 25 · grouped with another speaker · 192\.168\.1\.40/,
    );
    assert.match(sonosStatusText({ connected: false, model: "Sonos Era 100", host: "192.168.1.40" }), /off or unreachable/);
    assert.equal(sonosPairStateText("connecting", "Kitchen Sonos"), "Checking Kitchen Sonos…");
    assert.equal(sonosPairStateText("paired", "Kitchen Sonos"), "Found Kitchen Sonos.");
    assert.equal(sonosPairStateText("failed", "Kitchen Sonos"), "Could not reach Kitchen Sonos.");
  });
});
