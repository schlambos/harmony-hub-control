import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  WEBOS_TAG,
  isWebOsDevice,
  isWebOsEntry,
  makeWebOsId,
  normalizeWebOsHost,
  normalizeWebOsMac,
  validateWebOsForm,
  webOsAppsFromTv,
  webOsConfigOf,
  webOsDeviceSet,
  webOsIdOf,
  webOsInputsFromTv,
  webOsPairStateText,
  webOsSendBlocker,
  webOsSoundOutputLabel,
  webOsSoundOutputName,
  webOsSoundOutputsFromTv,
  webOsStatusText,
} from "../public/js/views/webos-model.js";
import { deviceDomainLabel, isHaDevice } from "../public/js/views/remote-model.js";
import { touchScreenState } from "../public/js/views/ir-model.js";

function sampleEntry({ id = 39000050, entity = "webos1a2b3c4d", name = "Living Room LG", host = "192.168.1.40", mac = "AA:BB:CC:11:22:33", paired = true } = {}) {
  return {
    Device: {
      "Id-": id,
      Name: name,
      Manufacturer: "LG",
      Model: "webOS TV",
      DeviceType: 1,
      DeviceTypeDisplayName: "Television",
      Transport: 64,
      AutoDetectedDevice: { Id: `${WEBOS_TAG}${id}` },
      Tokens: {
        Parameters: [
          { Key: "{d}", Value: entity },
          { Key: "{host}", Value: host },
          { Key: "{mac}", Value: mac },
          { Key: "{keySlot}", Value: paired ? "set" : "unset" },
        ],
      },
    },
    Commands: [{ Name: "PowerOn" }, { Name: "PowerOff" }, { Name: "VolumeUp" }],
    DeviceFeatures: [],
  };
}

describe("webos-model", () => {
  it("recognizes native LG webOS entries and keeps them distinct from HA devices", () => {
    const entry = sampleEntry();
    const device = { id: "39000050", name: "Living Room LG", transport: 64, entry };
    assert.equal(isWebOsEntry(entry), true);
    assert.equal(isWebOsDevice(device), true);
    assert.equal(webOsIdOf(device), "webos1a2b3c4d");
    assert.equal(isHaDevice(device), false);
    assert.equal(deviceDomainLabel(device), "LG webOS TV");
    assert.deepEqual(webOsConfigOf(entry), {
      entity: "webos1a2b3c4d",
      name: "Living Room LG",
      host: "192.168.1.40",
      mac: "AA:BB:CC:11:22:33",
      paired: true,
    });
  });

  it("marks webOS Touch screens as managed", () => {
    const entry = sampleEntry();
    const config = {
      deviceList: { DevicesWithFeatures: [entry] },
      mapList: { ButtonMaps: [] },
    };
    assert.equal(touchScreenState(config, "39000050"), "managed");
  });

  it("validates IPv4 hosts, optional MACs, and names strictly", () => {
    assert.equal(normalizeWebOsHost("192.168.1.40"), "192.168.1.40");
    assert.equal(normalizeWebOsHost(" 10.0.0.5 "), "10.0.0.5");
    assert.equal(normalizeWebOsHost("192.168.1.999"), null);
    assert.equal(normalizeWebOsHost("lg-tv.local"), null);

    assert.deepEqual(normalizeWebOsMac(""), { mac: "" });
    assert.deepEqual(normalizeWebOsMac("aa-bb-cc-11-22-33"), { mac: "AA:BB:CC:11:22:33" });
    assert.deepEqual(normalizeWebOsMac("aabbcc112233"), { mac: "AA:BB:CC:11:22:33" });
    assert.ok(normalizeWebOsMac("00:00:00:00:00:00").error);
    assert.ok(normalizeWebOsMac("FF:FF:FF:FF:FF:FF").error);
    assert.ok(normalizeWebOsMac("ZZ:BB:CC:11:22:33").error);

    const ok = validateWebOsForm({ name: "Theater LG", host: "192.168.1.40", mac: "aa:bb:cc:11:22:33" });
    assert.deepEqual(ok.spec, { name: "Theater LG", host: "192.168.1.40", mac: "AA:BB:CC:11:22:33" });

    const okNoMac = validateWebOsForm({ name: "Bedroom LG", host: "192.168.1.41", mac: "" });
    assert.deepEqual(okNoMac.spec, { name: "Bedroom LG", host: "192.168.1.41", mac: "" });

    assert.equal(validateWebOsForm({ name: "", host: "192.168.1.40" }).field, "name");
    assert.equal(validateWebOsForm({ name: 'Bad "Quote"', host: "192.168.1.40" }).field, "name");
    assert.equal(validateWebOsForm({ name: "LG", host: "bad" }).field, "host");
    assert.equal(validateWebOsForm({ name: "LG", host: "192.168.1.40", mac: "bad" }).field, "mac");
  });

  it("maps stable HDMI port IDs and visible apps for CommitWebOsDevices", () => {
    const tv = {
      inputs: [
        { id: "HDMI_1", label: "Apple TV" },
        { id: "HDMI_2", label: "PS5" },
        { id: "HDMI_2", label: "Duplicate" },
        { id: "AV_1", label: "AV" },
      ],
      apps: [
        { id: "netflix", title: "Netflix", command: "App Netflix" },
        { id: "cdp-30", title: "Plex", command: "App Plex" },
        { id: "bad", title: "Bad", command: "NotAnApp" },
      ],
    };
    assert.deepEqual(webOsInputsFromTv(tv), [
      { name: "HDMI 1", command: "Input HDMI 1" },
      { name: "HDMI 2", command: "Input HDMI 2" },
    ]);
    assert.deepEqual(webOsAppsFromTv(tv), [
      { name: "App Netflix", id: "netflix" },
      { name: "App Plex", id: "cdp-30" },
    ]);
  });

  it("turns only the sound outputs the TV reported into SoundOutput commands", () => {
    const tv = {
      soundOutputs: ["tv_speaker", "external_arc", "external_arc", "Bad", "x\"y", "_", "a".repeat(33), "new_box_2"],
    };
    assert.deepEqual(webOsSoundOutputsFromTv(tv), [
      { name: "SoundOutput TV Speaker", output: "tv_speaker" },
      { name: "SoundOutput HDMI ARC", output: "external_arc" },
      { name: "SoundOutput New Box 2", output: "new_box_2" },
    ]);
    assert.deepEqual(webOsSoundOutputsFromTv({}), []);
    assert.deepEqual(webOsSoundOutputsFromTv({ soundOutputs: ["a_b", "a__b"] }), [{ name: "SoundOutput A B", output: "a_b" }],
      "ids that read the same are offered once");
    assert.equal(webOsSoundOutputName("bt_soundbar"), "SoundOutput Bluetooth");
    assert.equal(webOsSoundOutputName("tv_external_speaker"), "SoundOutput TV and External Speaker");
    // Every fallback name fits the hub's 48-character command-name check.
    assert.ok(webOsSoundOutputName("a_".repeat(16)).length <= 48);

    const config = { deviceList: { DevicesWithFeatures: [sampleEntry()] } };
    const set = webOsDeviceSet(config, {
      add: { entity: "webos1a2b3c4d", name: "Living Room LG", host: "192.168.1.40", paired: true, soundOutputs: webOsSoundOutputsFromTv(tv) },
    });
    assert.equal(set.devices[0].soundOutputs.length, 3);
    const plain = webOsDeviceSet(config, { add: { entity: "webos1a2b3c4d", name: "Living Room LG", host: "192.168.1.40" } });
    assert.equal("soundOutputs" in plain.devices[0], false);
  });

  it("shows the current sound output on the status line", () => {
    const tv = { paired: true, connected: true, pointerReady: true, volume: 12, muted: false, host: "192.168.1.40" };
    assert.equal(webOsSoundOutputLabel({ soundOutput: "external_arc" }), "HDMI ARC");
    assert.equal(webOsSoundOutputLabel({ soundOutput: "<b>" }), "");
    assert.match(webOsStatusText({ ...tv, soundOutput: "external_arc" }), /Volume 12 · Sound: HDMI ARC · 192\.168\.1\.40/);
    assert.doesNotMatch(webOsStatusText(tv), /Sound:/);
  });

  it("builds CommitWebOsDevices device sets for add, edit, and remove without client-keys", () => {
    const config = { deviceList: { DevicesWithFeatures: [sampleEntry()] } };
    const id = makeWebOsId(new Set(["webos1a2b3c4d"]));
    assert.match(id, /^webos[0-9a-f]{8}$/);

    const added = webOsDeviceSet(config, {
      add: { entity: id, name: "Bedroom LG", host: "192.168.1.41", mac: "", paired: false },
    });
    assert.equal(added.devices.length, 2);
    assert.equal("clientKey" in added.devices[0], false);
    assert.equal("clientKey" in added.devices[1], false);

    const removed = webOsDeviceSet(config, { remove: "webos1a2b3c4d" });
    assert.deepEqual(removed.devices, []);
  });

  it("renders accurate paired/unpaired status and pairing guidance copy", () => {
    assert.match(webOsStatusText({ paired: false, host: "192.168.1.40" }), /Unpaired/);
    assert.match(webOsStatusText({ paired: true, connected: true, pointerReady: true, volume: 22, muted: false, host: "192.168.1.40" }), /Connected · Volume 22/);
    assert.match(webOsStatusText({ paired: true, connected: false, mac: "AA:BB:CC:11:22:33", host: "192.168.1.40" }), /Wake-on-LAN/);
    assert.match(webOsPairStateText("prompt", "Living Room LG"), /Accept/);
    assert.match(webOsPairStateText("denied", "Living Room LG"), /declined/);
  });
  it("blocks non-power commands for an off or unreachable TV instead of faking a send", () => {
    const on = { paired: true, connected: true, standby: false };
    const standby = { paired: true, connected: false, standby: true };
    const gone = { paired: true, connected: false, standby: false };
    assert.equal(webOsSendBlocker(on, "VolumeUp"), "");
    assert.equal(webOsSendBlocker(null, "VolumeUp"), "");
    assert.match(webOsSendBlocker(standby, "VolumeUp"), /off \(standby\)/);
    assert.match(webOsSendBlocker(gone, "DirectionUp"), /off or unreachable/);
    assert.match(webOsSendBlocker({ paired: false, connected: false }, "Mute"), /isn't paired/);
    for (const power of ["PowerOn", "PowerOff", "PowerToggle"]) {
      assert.equal(webOsSendBlocker(standby, power), "");
      assert.equal(webOsSendBlocker(gone, power), "");
    }
  });
});
