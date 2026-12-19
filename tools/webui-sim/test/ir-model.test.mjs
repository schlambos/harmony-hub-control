import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { saveDeviceKeys } from "../public/js/api.js";
import { deviceKeys } from "../public/js/views/remote-model.js";
import {
  LIMITS,
  DEVICE_TYPES,
  deviceTypeOptions,
  isSafeLabel,
  isSafeRunId,
  clampDelay,
  makeRunId,
  hbusDataIsEmpty,
  captureLooksEmpty,
  analyzeCapture,
  normalizeSignal,
  isNecHex,
  chunkCommands,
  parseIrdbLines,
  decodeEntities,
  harmonyRawFromTimings,
  prontoToHarmonyRaw,
  remoteCentralCommands,
  normalizeRemoteCentralPath,
  describeInventory,
  deviceUsage,
  deviceScreenRows,
  hasPairedScreenRemote,
  touchScreenKeyRows,
  touchScreenState,
  withoutDeviceMaps,
  withoutDeviceReferences,
} from "../public/js/views/ir-model.js";

describe("device remote screen keys", () => {
  it("reads the device's actual assignments and limits rows to physical screen-remote keys", () => {
    const device = { id: "2", commands: [{ name: "Hdmi1", functionId: 6 }, { name: "Info" }, { name: "1" }] };
    const config = { mapList: { ButtonMaps: [{
      ButtonMapIdentifier: "16417Device2",
      "ButtonMapId-": 52944100,
      MelodiousDeviceKeyOverrides: { Menu: "Hdmi1", Info: false },
      Buttons: [
        { __type: "HardRemoteButton", ButtonKey: "Menu", ButtonAction: { "DeviceId-": 2, CommandName: "Hdmi1" } },
        { __type: "HardRemoteButton", ButtonKey: "VolumeUp", ButtonAction: { "DeviceId-": 2, CommandName: "VolUp" } },
        { __type: "HardRemoteButton", ButtonKey: "Exit", ButtonAction: { "DeviceId-": 3, CommandName: "Foreign" } },
      ],
    }] } };
    const keys = new Map(touchScreenKeyRows(config, "2").map((row) => [row.key, row]));
    assert.equal(touchScreenState(config, "2"), "made");
    assert.equal(keys.size, 27);
    assert.deepEqual(keys.get("Menu"), { key: "Menu", label: "Menu", command: "Hdmi1", overridden: true });
    assert.deepEqual(keys.get("Info"), { key: "Info", label: "Info", command: null, overridden: true });
    assert.deepEqual(keys.get("VolumeUp"), { key: "VolumeUp", label: "Volume up", command: "VolUp", overridden: false });
    assert.equal(keys.get("Exit").command, null);
    assert.ok(keys.has("Home"));
    assert.ok(keys.has("DVR"));
    assert.ok(!keys.has("Number1"));
    const keypad = deviceKeys(device, config);
    assert.deepEqual(keypad.get("Menu").press, { deviceId: "2", command: "Hdmi1", functionId: 6 });
    assert.ok(!keypad.has("Info"));
    assert.equal(keypad.get("Number1").press.command, "1");
  });

  it("posts only changed keys or the reset flag, and detects an older hub", async (t) => {
    const posts = [];
    let reply = { ok: true, keysEdited: true, changed: true };
    t.mock.method(globalThis, "fetch", async (path, { method, body }) => {
      posts.push([path, method, JSON.parse(body)]);
      return { ok: true, text: async () => JSON.stringify(reply) };
    });
    const changes = new Map([["Menu", "Hdmi1"], ["Info", null]]);
    await saveDeviceKeys({ deviceId: 2, changes });
    await saveDeviceKeys({ deviceId: 2, reset: true });
    assert.deepEqual(posts, [
      ["/api/device-screen", "POST", { deviceId: "2", hardKeys: { Menu: { command: "Hdmi1" }, Info: { clear: true } } }],
      ["/api/device-screen", "POST", { deviceId: "2", resetKeys: true }],
    ]);
    reply = { ok: true, changed: false };
    await assert.rejects(saveDeviceKeys({ deviceId: 2, changes }), /Update the hub/);
  });
});

describe("device screen rows", () => {
  it("keeps number-pad digits and the 123 client row out of ordinary row editing", () => {
    const config = {
      deviceList: { DevicesWithFeatures: [{ Device: { "Id-": "2" }, Commands: [{ Name: "2" }] }] },
      mapList: { ButtonMaps: [
        {
          ButtonMapIdentifier: "16417Device2",
          MelodiousDeviceHiddenRows: { "2": { hidden: true, pad: 1 } },
          Buttons: [
            { __type: "SoftRemoteButton", FunctionGroupType: 0, TextOnRemote: "TV", MenuItem: { IndexInMenu: 0 },
              ButtonAction: { CommandName: "InputTv", "FunctionId-": 88 } },
            { __type: "SoftRemoteButton", FunctionGroupType: 2, TextOnRemote: "1", MenuItem: { IndexInMenu: 0 },
              ButtonAction: { CommandName: "1", "FunctionId-": 20 } },
            { __type: "SoftRemoteButton", FunctionGroupType: 36, TextOnRemote: "123", MenuItem: { IndexInMenu: 1 },
              ButtonAction: { __type: "ButtonClientAction", ActionName: "Numpad" } },
            { __type: "SoftRemoteButton", FunctionGroupType: 0, TextOnRemote: "Power", MenuItem: { IndexInMenu: 2 },
              ButtonAction: { CommandName: "PowerToggle", "FunctionId-": 116 } },
          ],
        },
      ] },
    };
    assert.deepEqual(deviceScreenRows(config, "2").map(({ commandName, index }) => ({ commandName, index })), [
      { commandName: "InputTv", index: 0 },
      { commandName: "PowerToggle", index: 2 },
    ]);
  });
});

describe("LIMITS", () => {
  it("exposes the hub buffer ceilings (declared size minus one)", () => {
    assert.equal(LIMITS.deviceId, 63);
    assert.equal(LIMITS.command, 127);
    assert.equal(LIMITS.name, 127);
    assert.equal(LIMITS.keycode, 511);
    assert.equal(LIMITS.raw, 2047);
    assert.equal(LIMITS.runId, 96);
    assert.equal(LIMITS.batchCommands, 1024);
    assert.equal(LIMITS.storedCommands, 2048);
    assert.equal(LIMITS.devices, 32);
  });

  it("is frozen", () => {
    assert.ok(Object.isFrozen(LIMITS));
  });
});

describe("DEVICE_TYPES", () => {
  it("lists exactly the five hub-recognized types", () => {
    assert.deepEqual([...DEVICE_TYPES], [
      "Television",
      "Amplifier",
      "Media Player",
      "Game Console",
      "Home Appliance",
    ]);
  });
});

describe("deviceTypeOptions", () => {
  it("offers the five types for a new device or a known type", () => {
    assert.deepEqual(deviceTypeOptions(undefined), [...DEVICE_TYPES]);
    assert.deepEqual(deviceTypeOptions(""), [...DEVICE_TYPES]);
    assert.deepEqual(deviceTypeOptions("Amplifier"), [...DEVICE_TYPES]);
  });

  it("keeps a stock type outside the five as the leading option", () => {
    assert.deepEqual(deviceTypeOptions("GameConsoleWithDvd"), ["GameConsoleWithDvd", ...DEVICE_TYPES]);
  });

  it("does not mutate DEVICE_TYPES", () => {
    deviceTypeOptions("Projector").push("x");
    assert.equal(DEVICE_TYPES.length, 5);
  });
});

describe("isSafeLabel", () => {
  it("accepts normal printable text within the limit", () => {
    assert.equal(isSafeLabel("Living room TV"), true);
    assert.equal(isSafeLabel("a"), true);
    assert.equal(isSafeLabel("a".repeat(127)), true);
  });

  it("rejects empty, too long, control chars, quote, and backslash", () => {
    assert.equal(isSafeLabel(""), false);
    assert.equal(isSafeLabel("a".repeat(128)), false);
    assert.equal(isSafeLabel("bad\u0001name"), false);
    assert.equal(isSafeLabel("bad\u007fname"), false);
    assert.equal(isSafeLabel('bad"name'), false);
    assert.equal(isSafeLabel("bad\\name"), false);
  });

  it("respects a custom max", () => {
    assert.equal(isSafeLabel("abc", 5), true);
    assert.equal(isSafeLabel("abcdef", 5), false);
  });

  it("coerces null/undefined to empty string", () => {
    assert.equal(isSafeLabel(null), false);
    assert.equal(isSafeLabel(undefined), false);
  });
});

describe("isSafeRunId", () => {
  it("accepts 1..96 chars of [A-Za-z0-9_.-]", () => {
    assert.equal(isSafeRunId("run_1"), true);
    assert.equal(isSafeRunId("a".repeat(96)), true);
    assert.equal(isSafeRunId("dry_abc-123.xyz"), true);
  });

  it("rejects empty, too long, and foreign chars", () => {
    assert.equal(isSafeRunId(""), false);
    assert.equal(isSafeRunId("a".repeat(97)), false);
    assert.equal(isSafeRunId("bad run"), false);
    assert.equal(isSafeRunId("bad/run"), false);
  });
});

describe("clampDelay", () => {
  it("clamps to 40..10000 with a floor fallback", () => {
    assert.equal(clampDelay("120"), 120);
    assert.equal(clampDelay("40"), 40);
    assert.equal(clampDelay("39"), 40);
    assert.equal(clampDelay("1"), 40);
    assert.equal(clampDelay("10000"), 10000);
    assert.equal(clampDelay("99999"), 10000);
  });

  it("falls back to the minimum for non-numeric input", () => {
    assert.equal(clampDelay("abc"), 40);
    assert.equal(clampDelay(""), 40);
    assert.equal(clampDelay(null), 40);
  });
});

describe("makeRunId", () => {
  it("produces a prefixed safe run id", () => {
    const id = makeRunId("dry");
    assert.ok(id.startsWith("dry_"));
    assert.ok(isSafeRunId(id));
  });

  it("uses the default prefix", () => {
    const id = makeRunId();
    assert.ok(id.startsWith("webui_"));
    assert.ok(isSafeRunId(id));
  });
});

describe("hbusDataIsEmpty / captureLooksEmpty", () => {
  it("detects an empty hbus data envelope", () => {
    assert.equal(hbusDataIsEmpty('{"data":{}}'), true);
    assert.equal(hbusDataIsEmpty('{"data":null}'), true);
    assert.equal(hbusDataIsEmpty('{"data":{"x":1}}'), false);
    assert.equal(hbusDataIsEmpty("not json"), false);
  });

  it("captureLooksEmpty matches the shell heuristic", () => {
    assert.equal(captureLooksEmpty(""), true);
    assert.equal(captureLooksEmpty("no payload returned"), true);
    assert.equal(captureLooksEmpty("IR timeout"), true);
    assert.equal(captureLooksEmpty('{"data":{}}'), true);
    assert.equal(captureLooksEmpty("F38000 P100 S200"), false);
  });

  it("a timing-less ir.cap status envelope reads empty (ha-melodious#30)", () => {
    const status = '{"cmd":"ir.cap","code":200,"id":"codex-1796457197-763667-3157"}';
    assert.equal(captureLooksEmpty(status), true);
    assert.equal(captureLooksEmpty("F61A8P384S1C2P384S1C2"), false);
  });
});

describe("analyzeCapture", () => {
  it("returns empty=true when nothing usable arrived", () => {
    const r = analyzeCapture({ raw: "", keycode: "", nec: "" });
    assert.equal(r.empty, true);
    assert.equal(r.mode, "");
    assert.equal(r.protocolId, 2);
  });

  it("decodes a keycode capture", () => {
    const r = analyzeCapture({ raw: "", keycode: "G:Toshiba 32 Bit:(0x1)(Repeat)():3", nec: "" });
    assert.equal(r.empty, false);
    assert.equal(r.mode, "keycode");
    assert.equal(r.keycode, "G:Toshiba 32 Bit:(0x1)(Repeat)():3");
  });

  it("decodes a nec capture", () => {
    const r = analyzeCapture({ raw: "", keycode: "", nec: "0x04FB08F7" });
    assert.equal(r.empty, false);
    assert.equal(r.mode, "nec");
    assert.equal(r.nec, "0x04FB08F7");
  });

  it("decodes a raw capture", () => {
    const r = analyzeCapture({ raw: "F38000 P100 S200", keycode: "", nec: "" });
    assert.equal(r.empty, false);
    assert.equal(r.mode, "raw");
    assert.equal(r.raw, "F38000 P100 S200");
  });

  it("a timing-less ir.cap status envelope is empty, never raw", () => {
    const r = analyzeCapture({
      raw: '{"cmd":"ir.cap","code":200,"id":"codex-1796457197-763667-3157"}',
      keycode: "",
      nec: "",
    });
    assert.equal(r.empty, true);
    assert.equal(r.mode, "");
  });

  it("defaults protocolId to 2 when missing or invalid", () => {
    assert.equal(analyzeCapture({ raw: "" }).protocolId, 2);
    assert.equal(analyzeCapture({ raw: "", protocolId: "x" }).protocolId, 2);
    assert.equal(analyzeCapture({ raw: "", protocolId: 0 }).protocolId, 2);
    assert.equal(analyzeCapture({ raw: "", protocolId: 5 }).protocolId, 5);
  });
});

describe("normalizeSignal", () => {
  it("defaults mode to auto and protocol to 2", () => {
    const r = normalizeSignal({ mode: "", protocol: "", keycode: "G:Toshiba", nec: "", raw: "" });
    assert.equal(r.mode, "auto");
    assert.equal(r.protocol, "2");
  });

  it("requires a keycode in keycode mode", () => {
    assert.throws(() => normalizeSignal({ mode: "keycode", keycode: "" }), /Harmony compact code is required/);
  });

  it("validates NEC hex in nec mode", () => {
    assert.throws(() => normalizeSignal({ mode: "nec", nec: "xyz" }), /NEC value must be 1-8 hex digits/);
    const r = normalizeSignal({ mode: "nec", nec: "0x04FB08F7" });
    assert.equal(r.nec, "0x04FB08F7");
  });

  it("requires raw data in raw mode", () => {
    assert.throws(() => normalizeSignal({ mode: "raw", raw: "" }), /Raw command data is required/);
  });

  it("requires some signal in auto mode", () => {
    assert.throws(() => normalizeSignal({ mode: "auto", keycode: "", nec: "", raw: "" }), /Learn or enter a signal/);
  });

  it("rejects oversized raw and keycode", () => {
    assert.throws(() => normalizeSignal({ mode: "raw", raw: "x".repeat(2048) }), /longer than 2047/);
    assert.throws(() => normalizeSignal({ mode: "keycode", keycode: "x".repeat(512) }), /longer than 511/);
  });
});

describe("isNecHex", () => {
  it("accepts optional 0x plus 1..8 hex digits", () => {
    assert.equal(isNecHex("04FB08F7"), true);
    assert.equal(isNecHex("0x04FB08F7"), true);
    assert.equal(isNecHex("ABC"), true);
  });

  it("rejects too long, non-hex, and empty", () => {
    assert.equal(isNecHex("04FB08F7AB"), false);
    assert.equal(isNecHex("xyz"), false);
    assert.equal(isNecHex(""), false);
  });
});

describe("chunkCommands", () => {
  it("splits names into chunks under the batch limit", () => {
    const names = ["Power", "VolUp", "VolDown", "Mute", "Menu"];
    const result = chunkCommands(names, 2);
    assert.equal(result.total, 5);
    assert.equal(result.dropped, 0);
    assert.equal(result.chunks.length, 3);
    assert.equal(result.chunks[0], "Power\nVolUp");
    assert.equal(result.chunks[1], "VolDown\nMute");
    assert.equal(result.chunks[2], "Menu");
  });

  it("drops invalid names and counts them", () => {
    const names = ["ok", 'bad"name', "also ok", ""];
    const result = chunkCommands(names, 100);
    assert.equal(result.total, 2);
    assert.equal(result.dropped, 2);
  });

  it("clamps chunk size to the batch limit", () => {
    const result = chunkCommands(["a", "b"], 99999);
    assert.equal(result.chunks.length, 1);
    assert.equal(result.chunks[0], "a\nb");
  });

  it("returns empty chunks for no valid names", () => {
    const result = chunkCommands([], 100);
    assert.equal(result.total, 0);
    assert.equal(result.chunks.length, 0);
  });
});

describe("parseIrdbLines", () => {
  it("parses pipe rows (name|keycode)", () => {
    const { rows, skipped } = parseIrdbLines("Power|G:Toshiba 32\nVolUp|G:Toshiba 33");
    assert.equal(rows.length, 2);
    assert.equal(rows[0].name, "Power");
    assert.equal(rows[0].mode, "keycode");
    assert.equal(rows[0].code, "G:Toshiba 32");
    assert.equal(skipped, 0);
  });

  it("parses three-part pipe rows (name|raw|code)", () => {
    const { rows } = parseIrdbLines("Power|raw|F38000 P100 S200");
    assert.equal(rows[0].mode, "raw");
    assert.equal(rows[0].code, "F38000 P100 S200");
  });

  it("parses IRDB CSV rows (name,protocol,device,subdevice,function)", () => {
    const { rows } = parseIrdbLines("Power,NEC,32,-1,8");
    assert.equal(rows[0].name, "Power");
    assert.equal(rows[0].mode, "irdb");
    assert.equal(rows[0].code, "NEC,32,-1,8");
  });

  it("skips the CSV header and blank lines", () => {
    const { rows, skipped } = parseIrdbLines("FunctionName,Protocol,Device,SubDevice,Function\n\nPower,NEC,32,-1,8");
    assert.equal(rows.length, 1);
    assert.equal(rows[0].name, "Power");
  });

  it("skips invalid names", () => {
    const { rows, skipped } = parseIrdbLines('bad"name|code');
    assert.equal(rows.length, 0);
    assert.equal(skipped, 1);
  });
});

describe("decodeEntities", () => {
  it("decodes named and numeric entities", () => {
    assert.equal(decodeEntities("&amp;&lt;&gt;&quot;"), '&<>"');
    assert.equal(decodeEntities("&#65;"), "A");
    assert.equal(decodeEntities("&#x41;"), "A");
    assert.equal(decodeEntities("&copy;"), "©");
  });

  it("leaves unknown entities intact", () => {
    assert.equal(decodeEntities("&unknown;"), "&unknown;");
  });
});

describe("harmonyRawFromTimings", () => {
  it("builds F<freq> P/S pairs from timings", () => {
    const raw = harmonyRawFromTimings(38000, [100, 200, 100, 200]);
    assert.ok(raw.startsWith("F9470")); // 38000 -> 0x9470
    assert.ok(raw.includes("P64")); // 100 -> 0x64
    assert.ok(raw.includes("SC8")); // 200 -> 0xC8
  });

  it("pads a 3-timing burst with a 100000 tail", () => {
    const raw = harmonyRawFromTimings(38000, [100, 200, 100]);
    assert.ok(raw.length > 0);
  });

  it("returns empty for too few timings", () => {
    assert.equal(harmonyRawFromTimings(38000, [100, 200]), "");
  });

  it("clamps frequency to 10..60 kHz", () => {
    const low = harmonyRawFromTimings(1000, [100, 200, 100, 200]);
    assert.ok(low.startsWith("F2710")); // 10000 -> 0x2710
    const high = harmonyRawFromTimings(99999, [100, 200, 100, 200]);
    assert.ok(high.startsWith("FEA60")); // 60000 -> 0xEA60
  });
});

describe("prontoToHarmonyRaw", () => {
  it("converts a learned (0000) Pronto frame", () => {
    // 0000 006D 0002 0002 + 4 timings — minimal frame that yields 4 timings
    const raw = prontoToHarmonyRaw("0000 006D 0002 0002 0010 0010 0020 0020");
    assert.ok(raw.length > 0);
    assert.ok(raw.startsWith("F"));
  });

  it("returns empty for non-learned (non-0000) frames", () => {
    assert.equal(prontoToHarmonyRaw("0100 006D 0002 0002 0010 0010 0020 0020"), "");
  });

  it("returns empty for too-short input", () => {
    assert.equal(prontoToHarmonyRaw("0000 006D"), "");
    assert.equal(prontoToHarmonyRaw(""), "");
  });
});

describe("remoteCentralCommands", () => {
  it("extracts Pronto hex runs from HTML", () => {
    // The extractor requires at least 10 hex words after the type code.
    const html = "<td>Power</td><td>0000 006D 0004 0004 0010 0010 0020 0020 0030 0030 0040 0040</td>";
    const rows = remoteCentralCommands(html);
    assert.ok(rows.length >= 1);
    assert.ok(rows[0].hex.startsWith("0000"));
  });

  it("returns empty for pages with no Pronto codes", () => {
    assert.deepEqual(remoteCentralCommands("<p>no codes here</p>"), []);
  });
});

describe("normalizeRemoteCentralPath", () => {
  it("normalizes a relative path into /cgi-bin/codes/", () => {
    assert.equal(normalizeRemoteCentralPath("lg/1234"), "/cgi-bin/codes/lg/1234");
  });

  it("keeps an absolute /cgi-bin/codes/ path", () => {
    assert.equal(normalizeRemoteCentralPath("/cgi-bin/codes/lg/1234"), "/cgi-bin/codes/lg/1234");
  });

  it("extracts the path from a remotecentral.com URL", () => {
    assert.equal(
      normalizeRemoteCentralPath("https://www.remotecentral.com/cgi-bin/codes/lg/1234"),
      "/cgi-bin/codes/lg/1234",
    );
  });

  it("returns empty for anchors and query-only strings", () => {
    assert.equal(normalizeRemoteCentralPath("#section"), "");
    assert.equal(normalizeRemoteCentralPath("?q=1"), "");
  });
});

describe("describeInventory", () => {
  it("shapes a populated inventory", () => {
    const inv = describeInventory({
      ok: true,
      deviceCount: 2,
      totalCommandCount: 10,
      devices: [
        {
          id: "1",
          name: "TV",
          manufacturer: "Samsung",
          model: "UN55",
          type: "Television",
          commands: [
            { id: "c1", name: "Power", keycode: "G:1", protocolId: 2, learned: true, raw: false },
          ],
        },
        {
          id: "2",
          name: "Amp",
          commands: [],
        },
      ],
    });
    assert.equal(inv.ok, true);
    assert.equal(inv.deviceCount, 2);
    assert.equal(inv.totalCommandCount, 10);
    assert.equal(inv.devices.length, 2);
    assert.equal(inv.devices[0].commands.length, 1);
    assert.equal(inv.devices[0].commands[0].name, "Power");
    assert.equal(inv.devices[0].commands[0].protocolId, 2);
    assert.equal(inv.devices[0].commands[0].learned, true);
  });

  it("falls back to defaults for missing fields", () => {
    const inv = describeInventory({ ok: false });
    assert.equal(inv.ok, false);
    assert.equal(inv.deviceCount, 0);
    assert.equal(inv.totalCommandCount, 0);
    assert.equal(inv.displayDeviceLimit, LIMITS.devices);
    assert.equal(inv.storageCommandLimit, LIMITS.storedCommands);
    assert.equal(inv.batchCommandLimit, LIMITS.batchCommands);
    assert.deepEqual(inv.devices, []);
  });

  it("coerces device and command fields to safe strings", () => {
    const inv = describeInventory({
      ok: true,
      devices: [{ id: 1, name: null, commands: [{ id: null, name: undefined, keycode: 0 }] }],
    });
    assert.equal(inv.devices[0].id, "1");
    assert.equal(inv.devices[0].name, "");
    assert.equal(inv.devices[0].commands[0].name, "");
    assert.equal(inv.devices[0].commands[0].keycode, "0");
  });
});

const FIXTURE = JSON.parse(readFileSync(
  join(dirname(fileURLToPath(import.meta.url)), "../fixtures/activity-config.json"), "utf8"));

const USAGE_CONFIG = {
  revision: "r1",
  activityList: {
    Activities: [
      { "Id-": 10, Name: "Watch TV", Roles: [{ "DeviceId-": 1 }, { "DeviceId-": 2 }] },
      { "Id-": 11, Name: "Music", Roles: [{ "DeviceId-": 3 }] },
    ],
  },
  mapList: {
    ButtonMaps: [
      { ButtonMapIdentifier: "16414Activity10", "ActivityId-": 10, Buttons: [{ ButtonAction: { "DeviceId-": 1 } }] },
      { ButtonMapIdentifier: "16414Root", Buttons: [{ ButtonLongPressAction: { "DeviceId-": 4 } }] },
      { ButtonMapIdentifier: "16417Device1", "DeviceId-": 1, Buttons: [{ ButtonAction: { "DeviceId-": 1 } }] },
      { ButtonMapIdentifier: "16417Device5", "DeviceId-": 5, Buttons: [{ ButtonAction: { "DeviceId-": 5 } }] },
      { ButtonMapIdentifier: "16417Device6", "DeviceId-": 6, Buttons: [{ ButtonAction: { "DeviceId-": 7 } }] },
    ],
    Extra: "kept",
  },
  functionList: {
    FunctionMaps: [
      { __type: "ActivityFunctionMap", "ActivityId-": 11, FunctionGroups: [{ Functions: [{ "DeviceId-": 3 }] }] },
      { __type: "DeviceFunctionMap", "DeviceId-": 5, FunctionGroups: [] },
    ],
  },
  deviceList: { DevicesWithFeatures: [{ Device: { "Id-": 6, Name: "Receiver" } }] },
};

describe("deviceUsage", () => {
  it("names the activities that use a device and counts its own maps", () => {
    assert.deepEqual(deviceUsage(USAGE_CONFIG, "1"), {
      uses: ['activity "Watch TV" (a device role)', 'a button in activity "Watch TV"'],
      ownMaps: 1,
      cleanable: [],
    });
    /* Device 3's function-map entry is an on-screen function, not a role:
       it no longer blocks on its own (it is cleaned up with the delete). */
    assert.deepEqual(deviceUsage(USAGE_CONFIG, 3), {
      uses: ['activity "Music" (a device role)'],
      ownMaps: 0,
      cleanable: ['on-screen functions of activity "Music"'],
    });
  });

  it("reports the remote's home screen and other devices' screens", () => {
    assert.deepEqual(deviceUsage(USAGE_CONFIG, 4), {
      uses: ["a button on the remote's home screen"],
      ownMaps: 0,
      cleanable: [],
    });
    assert.deepEqual(deviceUsage(USAGE_CONFIG, 7), {
      uses: ['a button on the device screen of "Receiver"'],
      ownMaps: 0,
      cleanable: [],
    });
  });

  it("treats a device named only by its own maps as free to delete", () => {
    assert.deepEqual(deviceUsage(USAGE_CONFIG, 5), { uses: [], ownMaps: 2, cleanable: [] });
    assert.deepEqual(deviceUsage(USAGE_CONFIG, 99), { uses: [], ownMaps: 0, cleanable: [] });
  });

  it("matches ids exactly", () => {
    const config = { activityList: { Activities: [{ "Id-": 1, Name: "A", Roles: [{ "DeviceId-": 55 }] }] } };
    assert.deepEqual(deviceUsage(config, 5), { uses: [], ownMaps: 0, cleanable: [] });
  });

  it("finds a role use and the device's own screen in the sim fixture", () => {
    const usage = deviceUsage(FIXTURE, 65521940);
    assert.ok(usage.uses.some((u) => u.startsWith('activity "Smart TV"')), usage.uses.join("; "));
    assert.equal(usage.ownMaps, 1);
  });

  /* #469: references the editors do not show (or cannot remove) must not
     block the delete as if they were roles or buttons. */
  it("classifies start/end steps as cleanable, not as a use", () => {
    const config = {
      activityList: { Activities: [{
        "Id-": 10, Name: "Watch TV", Roles: [{ "DeviceId-": 2 }],
        EnterActions: [
          { __type: "CommandActivityAction", ActionOrder: 0, "DeviceId-": 9, CommandName: "PowerOn" },
          { __type: "DelayActivityAction", ActionOrder: 1, Duration: 1 },
        ],
        LeaveActions: [{ __type: "CommandActivityAction", ActionOrder: 0, "DeviceId-": 9, CommandName: "PowerOff" }],
      }] },
    };
    const usage = deviceUsage(config, 9);
    assert.deepEqual(usage.uses, []);
    assert.deepEqual(usage.cleanable, ['start/end steps of activity "Watch TV"']);
  });

  it("classifies sequence steps in activity and root maps as cleanable", () => {
    const config = {
      activityList: { Activities: [{ "Id-": 10, Name: "Watch TV", Roles: [] }] },
      mapList: { ButtonMaps: [
        { ButtonMapIdentifier: "16422Activity10", "ActivityId-": 10, Buttons: [],
          Sequences: [{ SequenceId: 1, Name: "Power", Actions: [{ __type: "ButtonCommandAction", "DeviceId-": 9, CommandName: "PowerOn" }] }] },
        { ButtonMapIdentifier: "16422Root", Buttons: [],
          Sequences: [{ SequenceId: 2, Name: "Lights", Actions: [{ __type: "ButtonCommandAction", "DeviceId-": 9, CommandName: "On" }] }] },
      ] },
    };
    const usage = deviceUsage(config, 9);
    assert.deepEqual(usage.uses, []);
    assert.deepEqual(usage.cleanable, [
      'sequence steps in activity "Watch TV"',
      "sequence steps on the remote's home screen",
    ]);
  });

  it("classifies activity function-map entries as cleanable", () => {
    const config = {
      activityList: { Activities: [{ "Id-": 10, Name: "Watch TV", Roles: [] }] },
      functionList: { FunctionMaps: [
        { __type: "ActivityFunctionMap", "ActivityId-": 10,
          FunctionGroups: [{ Functions: [{ "DeviceId-": 9, Name: "Power" }, { "DeviceId-": 2, Name: "Vol" }] }] },
      ] },
    };
    const usage = deviceUsage(config, 9);
    assert.deepEqual(usage.uses, []);
    assert.deepEqual(usage.cleanable, ['on-screen functions of activity "Watch TV"']);
  });

  it("still names a sequence step on another device's screen as a use", () => {
    const config = {
      deviceList: { DevicesWithFeatures: [{ Device: { "Id-": 6, Name: "Receiver" } }] },
      mapList: { ButtonMaps: [
        { ButtonMapIdentifier: "16417Device6", "DeviceId-": 6, Buttons: [],
          Sequences: [{ SequenceId: 1, Name: "All power", Actions: [{ __type: "ButtonCommandAction", "DeviceId-": 9, CommandName: "PowerOn" }] }] },
      ] },
    };
    const usage = deviceUsage(config, 9);
    assert.deepEqual(usage.uses, ['the device screen of "Receiver"']);
    assert.deepEqual(usage.cleanable, []);
  });

  it("names home-control buttons plainly, on the home screen and in an activity", () => {
    const homeButton = (key, deviceId) => ({
      __type: "HardRemoteButton", ButtonKey: key,
      ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": deviceId, CommandName: "On" },
    });
    const config = {
      activityList: { Activities: [{ "Id-": 10, Name: "Watch TV", Roles: [] }] },
      mapList: { ButtonMaps: [
        { ButtonMapIdentifier: "16422Root", Buttons: [homeButton("Ha1", 9)] },
        { ButtonMapIdentifier: "16422Activity10", "ActivityId-": 10, Buttons: [homeButton("Ha2", 8)] },
      ] },
    };
    assert.deepEqual(deviceUsage(config, 9).uses, ["a home-control button on the remote's home screen"]);
    assert.deepEqual(deviceUsage(config, 8).uses, ['a home-control button in activity "Watch TV"']);
  });

  it("names a display role as the power/input role", () => {
    const config = {
      activityList: { Activities: [{
        "Id-": 10, Name: "Watch TV",
        Roles: [{ __type: "DisplayActivityRole", "DeviceId-": 9 }],
      }] },
    };
    assert.deepEqual(deviceUsage(config, 9).uses, ['activity "Watch TV" (display role)']);
  });
});

describe("withoutDeviceReferences", () => {
  const config = () => structuredClone({
    activityList: { Activities: [{
      "Id-": 10, Name: "Watch TV",
      Roles: [{ __type: "DisplayActivityRole", "DeviceId-": 2 }],
      EnterActions: [
        { __type: "CommandActivityAction", ActionOrder: 0, "DeviceId-": 9, CommandName: "PowerOn" },
        { __type: "DelayActivityAction", ActionOrder: 1, Duration: 2 },
        { __type: "CommandActivityAction", ActionOrder: 2, "DeviceId-": 2, CommandName: "Input" },
      ],
      LeaveActions: [{ __type: "CommandActivityAction", ActionOrder: 0, "DeviceId-": 9, CommandName: "PowerOff" }],
    }] },
    mapList: { Extra: "kept", ButtonMaps: [
      { ButtonMapIdentifier: "16417Device9", "DeviceId-": 9, Buttons: [{ ButtonAction: { "DeviceId-": 9 } }] },
      { ButtonMapIdentifier: "16422Activity10", "ActivityId-": 10, Buttons: [],
        Sequences: [{ SequenceId: 1, Name: "Power", Actions: [
          { __type: "ButtonCommandAction", "DeviceId-": 9, CommandName: "PowerOn" },
          { __type: "ButtonDelayAction", Duration: 1, Order: 1 },
        ] }] },
    ] },
    functionList: { FunctionMaps: [
      { __type: "ActivityFunctionMap", "ActivityId-": 10, FunctionGroups: [{ Functions: [{ "DeviceId-": 9 }, { "DeviceId-": 2 }] }] },
      { __type: "DeviceFunctionMap", "DeviceId-": 9, FunctionGroups: [] },
    ] },
  });

  it("strips steps, sequence steps and functions and drops the device's own maps", () => {
    const cfg = config();
    const { activityList, mapList, functionList } = withoutDeviceReferences(cfg, 9);
    const activity = activityList.Activities[0];
    assert.deepEqual(activity.EnterActions, [
      { __type: "DelayActivityAction", ActionOrder: 0, Duration: 2 },
      { __type: "CommandActivityAction", ActionOrder: 1, "DeviceId-": 2, CommandName: "Input" },
    ]);
    assert.deepEqual(activity.LeaveActions, []);
    /* A real role use is not stripped here: the delete is blocked first. */
    assert.deepEqual(activity.Roles, [{ __type: "DisplayActivityRole", "DeviceId-": 2 }]);
    assert.deepEqual(mapList.ButtonMaps.map((m) => m.ButtonMapIdentifier), ["16422Activity10"]);
    assert.deepEqual(mapList.ButtonMaps[0].Sequences[0].Actions, [{ __type: "ButtonDelayAction", Duration: 1, Order: 1 }]);
    assert.equal(mapList.Extra, "kept");
    assert.deepEqual(functionList.FunctionMaps, [
      { __type: "ActivityFunctionMap", "ActivityId-": 10, FunctionGroups: [{ Functions: [{ "DeviceId-": 2 }] }] },
    ]);
    /* The input config is untouched. */
    assert.equal(cfg.activityList.Activities[0].EnterActions.length, 3);
    assert.equal(cfg.mapList.ButtonMaps.length, 2);
  });

  it("leaves a config with no such references unchanged in content", () => {
    const cfg = config();
    const stripped = withoutDeviceReferences(cfg, 42);
    assert.deepEqual(
      JSON.stringify([stripped.activityList, stripped.mapList, stripped.functionList]),
      JSON.stringify([cfg.activityList, cfg.mapList, cfg.functionList]));
  });
});

describe("withoutDeviceMaps", () => {
  it("drops only the device's own maps and keeps the rest of each list", () => {
    const { mapList, functionList } = withoutDeviceMaps(USAGE_CONFIG, 5);
    assert.deepEqual(mapList.ButtonMaps.map((m) => m.ButtonMapIdentifier),
      ["16414Activity10", "16414Root", "16417Device1", "16417Device6"]);
    assert.equal(mapList.Extra, "kept");
    assert.deepEqual(functionList.FunctionMaps.map((m) => m.__type), ["ActivityFunctionMap"]);
  });

  it("leaves the config untouched", () => {
    withoutDeviceMaps(USAGE_CONFIG, 1);
    assert.equal(USAGE_CONFIG.mapList.ButtonMaps.length, 5);
    assert.equal(USAGE_CONFIG.functionList.FunctionMaps.length, 2);
  });
});
describe("touchScreenState", () => {
  const touchMap = (identifier, mapId, extra = {}) => ({
    ButtonMapIdentifier: identifier, "ButtonMapId-": mapId, "SurfaceId-": 14551427, "RemoteId-": 12345678, ...extra,
  });
  const config = (maps, devices = []) => ({
    mapList: { ButtonMaps: maps },
    deviceList: { DevicesWithFeatures: devices.map((Device) => ({ Device })) },
  });
  const maps = [touchMap("16417Device1", 46597140), touchMap("16417Device2", 52944100), touchMap("16417Activity9", 52944093)];
  const devices = [{ "Id-": 1 }, { "Id-": 2 }, { "Id-": 3 }, { "Id-": 4, AutoDetectedDevice: { Id: "melodious-ha-4" } }];

  it("tells Logitech's screens from ones made on the hub", () => {
    assert.equal(touchScreenState(config(maps, devices), "1"), "logitech");
    assert.equal(touchScreenState(config(maps, devices), 2), "made");
  });

  it("offers a screen when the hub has a Touch and the device has none", () => {
    assert.equal(touchScreenState(config(maps, devices), "3"), "none");
  });

  it("leaves Home Assistant devices to the device set", () => {
    assert.equal(touchScreenState(config(maps, devices), "4"), "managed");
  });

  it("offers nothing without a Touch screen to copy or a paired screen remote", () => {
    assert.equal(touchScreenState(config([touchMap("16414Root", 40550459)], devices), "3"), "no-touch");
    assert.equal(touchScreenState(config([touchMap("16417Activity9", 52944093, { "SurfaceId-": null })], devices), "3"), "no-touch");
    assert.equal(touchScreenState(config([touchMap("16414Root", 40550459)], devices), "3", { screenRemotePaired: false }), "no-touch");
  });

  // #297: a hub set up offline has no Logitech 16417 map, only the wizard's
  // null-surface activity maps, or none; the hub builds the screen anyway.
  it("offers a screen with no map to copy when a screen remote is paired (#297)", () => {
    const paired = { screenRemotePaired: true };
    assert.equal(touchScreenState(config([touchMap("16414Root", 40550459)], devices), "3", paired), "none");
    const nullSurface = { "SurfaceId-": null, "ButtonMapSurfaceId-": null, "RemoteId-": null };
    assert.equal(touchScreenState(config([touchMap("16417Activity9", 52944093, nullSurface)], devices), "3", paired), "none");
    assert.equal(touchScreenState(config([], devices), "3", paired), "none");
  });

  it("a paired screen remote changes nothing for a device that has its screen or a managed one", () => {
    const paired = { screenRemotePaired: true };
    assert.equal(touchScreenState(config(maps, devices), "1", paired), "logitech");
    assert.equal(touchScreenState(config(maps, devices), "2", paired), "made");
    assert.equal(touchScreenState(config(maps, devices), "3", paired), "none");
    assert.equal(touchScreenState(config(maps, devices), "4", paired), "managed");
  });
});

describe("hasPairedScreenRemote", () => {
  const rf = (devices, code = 200) => ({ code, data: { EquadID: "13", Devices: devices } });
  const ultimate = { EquadID: 16417, DeviceIndex: 1, RFID: "0xab", SkinId: 102 };

  it("finds a paired screen remote of any skin in rf.info", () => {
    assert.equal(hasPairedScreenRemote(rf([ultimate])), true);
    assert.equal(hasPairedScreenRemote(rf([{ ...ultimate, SkinId: 111, DeviceIndex: "2" }])), true);
    assert.equal(hasPairedScreenRemote(`rf.info\n${JSON.stringify(rf([{ EquadID: "16414", DeviceIndex: 1 }, ultimate]))}`), true);
  });

  it("is false for remotes without a screen, the hub's own slot, or no rf.info answer", () => {
    assert.equal(hasPairedScreenRemote(rf([{ EquadID: "16414", DeviceIndex: 1 }, { EquadID: "16422", DeviceIndex: 2 }])), false);
    assert.equal(hasPairedScreenRemote(rf([{ ...ultimate, DeviceIndex: 0 }])), false);
    assert.equal(hasPairedScreenRemote(rf([ultimate], 500)), false);
    assert.equal(hasPairedScreenRemote(undefined), false);
    assert.equal(hasPairedScreenRemote("not json"), false);
  });
});
