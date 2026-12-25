import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  BUILTIN_HUB_PROTOCOLS,
  LEGACY_BUILTIN_HUB_PROTOCOLS,
  catalogRows,
  hubCatalogSupport,
  hubProtocolNames,
  supportedHubProtocolNames,
  describeCatalogRows,
  isCatalogPackage,
  isValidProtocolRecord,
  missingProtocolsHint,
  packageProtocols,
} from "../public/js/logitech-catalog.js";

const PKG = {
  schema_version: "0.2.0",
  resources: {
    global_language_commands: [
      { Name: "PowerOn", KeyCode: "G:Sony 15 Bit:()(0x3A0C)():3", ProtocolId: 17 },
      { Name: "PowerOff", KeyCode: "G:Sony 15 Bit:()(0x7A0C)():3", ProtocolId: 17 },
      { Name: "VolumeUp", KeyCode: "G:Sony 15 Bit:()(0x240C)():3", ProtocolId: 17 },
      { Name: "SmartKey", KeyCode: "G:RC6 Mode 0:()(0x1)():0", ProtocolId: 999 },
      { Name: "LearnedRaw", KeyCode: "", Raw: "F38000P500S500" },
      { Name: "Broken", KeyCode: "", Raw: "" },
      { Name: "", KeyCode: "G:Sony 15 Bit:()(0x1)():3", ProtocolId: 17 },
    ],
  },
};

// Issue #243 fixture: all 17 Samsung HW-Q990D KeyCodes (ProtocolId 686, Raw null).
const ISSUE_243_SAMSUNG_PKG = {
  schema_version: "0.2.0",
  resources: {
    global_language_commands: [
      { Name: "BluetoothPairing", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x0B946)():3", ProtocolId: 686, Raw: null },
      { Name: "DirectionDown", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x0AD52)():3", ProtocolId: 686, Raw: null },
      { Name: "DirectionLeft", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x00DF2)():3", ProtocolId: 686, Raw: null },
      { Name: "DirectionRight", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x08D72)():3", ProtocolId: 686, Raw: null },
      { Name: "DirectionUp", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x02DD2)():3", ProtocolId: 686, Raw: null },
      { Name: "Info", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x043BC)():3", ProtocolId: 686, Raw: null },
      { Name: "Mute", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x08E71)():3", ProtocolId: 686, Raw: null },
      { Name: "Pause", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x051AE)():3", ProtocolId: 686, Raw: null },
      { Name: "Play", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x051AE)():3", ProtocolId: 686, Raw: null },
      { Name: "PowerToggle", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x00EF1)():3", ProtocolId: 686, Raw: null },
      { Name: "Select", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x051AE)():3", ProtocolId: 686, Raw: null },
      { Name: "SoundControl", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x0659A)():3", ProtocolId: 686, Raw: null },
      { Name: "SoundMode", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x0DE21)():3", ProtocolId: 686, Raw: null },
      { Name: "Source", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x0AE51)():3", ProtocolId: 686, Raw: null },
      { Name: "VolumeDown", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x01EE1)():3", ProtocolId: 686, Raw: null },
      { Name: "VolumeUp", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x0EE11)():3", ProtocolId: 686, Raw: null },
      { Name: "WakeUp", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x009F6)():3", ProtocolId: 686, Raw: null },
    ],
  },
};

// Apple TV 4K (global id 274100) fixture: Logitech's command set splits across
// Toshiba 32 Bit (16 commands) and Cambridge 32 Bit Dual (Pause, Play, Select).
const APPLE_TV_4K_PKG = {
  schema_version: "0.2.0",
  resources: {
    global_language_commands: [
      { Name: "Back", KeyCode: "G:Toshiba 32 Bit:(0x77E1C080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "DirectionDown", KeyCode: "G:Toshiba 32 Bit:(0x77E13080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "DirectionLeft", KeyCode: "G:Toshiba 32 Bit:(0x77E19080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "DirectionRight", KeyCode: "G:Toshiba 32 Bit:(0x77E16080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "DirectionUp", KeyCode: "G:Toshiba 32 Bit:(0x77E15080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "FastForward", KeyCode: "G:Toshiba 32 Bit:(0x77E16080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "Home", KeyCode: "G:Toshiba 32 Bit:(0x77E1C080_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat)()():3", ProtocolId: 2, Raw: null },
      { Name: "Menu", KeyCode: "G:Toshiba 32 Bit:(0x77E1C080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "Pair", KeyCode: "G:Toshiba 32 Bit:(0x07E14080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "Pause", KeyCode: "G:Cambridge 32 Bit Dual:(0x881E057F_0x881E5F7F)(Repeat)():3", ProtocolId: 55, Raw: null },
      { Name: "Play", KeyCode: "G:Cambridge 32 Bit Dual:(0x881E057F_0x881E5F7F)(Repeat)():3", ProtocolId: 55, Raw: null },
      { Name: "Reboot", KeyCode: "G:Toshiba 32 Bit:(0x77E11880)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "Rewind", KeyCode: "G:Toshiba 32 Bit:(0x77E19080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "Select", KeyCode: "G:Cambridge 32 Bit Dual:(0x881EC57F_0x881E5F7F)(Repeat)():3", ProtocolId: 55, Raw: null },
      { Name: "SkipBack", KeyCode: "G:Toshiba 32 Bit:(0xA7E1A480)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "SkipForward", KeyCode: "G:Toshiba 32 Bit:(0xA7E1C480)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "Stop", KeyCode: "G:Toshiba 32 Bit:(0xA7E18C80)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "UnPair", KeyCode: "G:Toshiba 32 Bit:(0x07E12080)(Repeat)():3", ProtocolId: 2, Raw: null },
      { Name: "VideoMode", KeyCode: "G:Toshiba 32 Bit:(0x77E1E880)(Repeat)():3", ProtocolId: 2, Raw: null },
    ],
  },
};

const VALID_BUNDLED_PROTOCOL = {
  __type: "IrProtocol",
  "Id-": 777,
  Name: "Fixture Custom 24 Bit",
  CarrierFrequency: 38000,
  IRSegments: [{ Header: [{ Value: 4000, Type: 1 }], Payload: { NumberOfBits: 24, Encodings: [] }, Trailer: [], TotalLength: 45000, Name: "Fixture Custom 24 Bit" }],
  CodeSegments: [],
  KeyCode: { Start: null, Repeat: [{ SegmentType: 1, SegmentName: "Fixture Custom 24 Bit" }], Finish: null },
};

it("isCatalogPackage accepts only 0.2.0 packages with a commands array", () => {
  assert.equal(isCatalogPackage(PKG), true);
  assert.equal(isCatalogPackage({ schema_version: "0.2.0", resources: { global_language_commands: [] } }), true);
  for (const bad of [null, [], {}, "0.2.0", { ...PKG, schema_version: "1.0" }, { schema_version: "0.2.0", resources: { global_language_commands: {} } }]) assert.equal(isCatalogPackage(bad), false);
});

describe("catalogRows", () => {
  it("imports only KeyCodes whose protocol is on the hub", () => {
    const result = catalogRows(PKG, ["Sony 15 Bit", "Toshiba 32 Bit"]);
    assert.deepEqual(result.rows.map((r) => r.name), ["PowerOn", "PowerOff", "VolumeUp", "LearnedRaw"]);
    assert.deepEqual(result.protocolsUsed, ["Sony 15 Bit"]);
    assert.deepEqual(result.missingProtocols, ["RC6 Mode 0"]);
    assert.deepEqual(result.protocolsToAdd, []);
    assert.equal(result.skipped.length, 3);
    assert.match(result.skipped[0].reason, /RC6 Mode 0/);
  });

  it("refuses every KeyCode when no protocol list is known", () => {
    const result = catalogRows(PKG, []);
    assert.deepEqual(result.rows.map((r) => r.name), ["LearnedRaw"]);
    assert.deepEqual(result.missingProtocols.sort(), ["RC6 Mode 0", "Sony 15 Bit"]);
  });

  it("handles a package without commands", () => {
    const result = catalogRows({ resources: {} }, ["Sony 15 Bit"]);
    assert.equal(result.rows.length, 0);
    assert.equal(result.skipped.length, 0);
  });

  it("summarises importable, skipped and missing protocols", () => {
    const text = describeCatalogRows(catalogRows(PKG, ["Sony 15 Bit"]));
    assert.match(text, /4 importable/);
    assert.match(text, /Sony 15 Bit/);
    assert.match(text, /missing on hub: RC6 Mode 0/);
  });

  it("counts KeyCodes as importable when their protocol is validly bundled in resources.protocols", () => {
    const pkgWithBundled = {
      schema_version: "0.2.0",
      resources: {
        global_language_commands: [
          { Name: "PowerOn", KeyCode: "G:Fixture Custom 24 Bit:()(0x123456)():3", ProtocolId: 777 },
          { Name: "UnknownProto", KeyCode: "G:Still Missing:()(0x1)():3", ProtocolId: 888 },
        ],
        protocols: [
          VALID_BUNDLED_PROTOCOL,
          { __type: "HidProtocol", "Id-": 999997, Name: "HID 16 Bit" },
          { __type: "IrProtocol", "Id-": 888, Name: "Still Missing", CarrierFrequency: 0, IRSegments: [], KeyCode: {} },
        ],
      },
    };
    const result = catalogRows(pkgWithBundled, supportedHubProtocolNames({ Protocols: [] }));
    assert.deepEqual(result.rows.map((r) => r.name), ["PowerOn"]);
    assert.deepEqual(result.protocolsUsed, ["Fixture Custom 24 Bit"]);
    assert.deepEqual(result.protocolsToAdd, [VALID_BUNDLED_PROTOCOL]);
    assert.deepEqual(result.missingProtocols, ["Still Missing"]);
    assert.match(describeCatalogRows(result), /adds protocols: Fixture Custom 24 Bit/);

    // Already on hub -> not re-added in protocolsToAdd
    const alreadyOnHub = catalogRows(pkgWithBundled, ["Fixture Custom 24 Bit"]);
    assert.deepEqual(alreadyOnHub.rows.map((r) => r.name), ["PowerOn"]);
    assert.deepEqual(alreadyOnHub.protocolsToAdd, []);
  });

  it("validates bundled protocol records strictly", () => {
    assert.equal(isValidProtocolRecord(VALID_BUNDLED_PROTOCOL), true);
    assert.equal(isValidProtocolRecord({ ...VALID_BUNDLED_PROTOCOL, __type: "HidProtocol" }), false);
    assert.equal(isValidProtocolRecord({ ...VALID_BUNDLED_PROTOCOL, "Id-": 0 }), false);
    assert.equal(isValidProtocolRecord({ ...VALID_BUNDLED_PROTOCOL, Name: "Bad:Name" }), false);
    assert.equal(isValidProtocolRecord({ ...VALID_BUNDLED_PROTOCOL, CarrierFrequency: 500 }), false);
    assert.equal(isValidProtocolRecord({ ...VALID_BUNDLED_PROTOCOL, IRSegments: [], CodeSegments: [] }), false);
    assert.equal(isValidProtocolRecord({ ...VALID_BUNDLED_PROTOCOL, KeyCode: null }), false);
    assert.deepEqual(packageProtocols({ resources: { protocols: [VALID_BUNDLED_PROTOCOL, VALID_BUNDLED_PROTOCOL] } }), [VALID_BUNDLED_PROTOCOL]);
  });

  it("names missing protocols and how to get them from Logitech", () => {
    assert.equal(missingProtocolsHint([]), "");
    const hint = missingProtocolsHint(["RC6 Mode 0", "Sharp 15 Bit 2"]);
    assert.match(hint, /IR protocol RC6 Mode 0, Sharp 15 Bit 2/);
    assert.match(hint, /Download the device from the Logitech catalog again and the protocols come with it\.$/);
    assert.doesNotMatch(hint, /IRDB|Flipper|original remote/i);
  });
});

describe("hubProtocolNames", () => {
  it("reads names out of a ProtocolList export", () => {
    assert.deepEqual(
      hubProtocolNames({ Protocols: [{ Name: "Sony 15 Bit" }, { Name: "Toshiba 32 Bit" }, {}] }),
      ["Sony 15 Bit", "Toshiba 32 Bit"],
    );
    assert.deepEqual(hubProtocolNames(null), []);
  });
});

describe("supportedHubProtocolNames", () => {
  it("includes built-in hub protocols on a fresh hub with an empty ProtocolList, including Samsung 16 and 20 Bit (#243)", () => {
    assert.deepEqual(BUILTIN_HUB_PROTOCOLS, [
      "Toshiba 32 Bit",
      "Sony 15 Bit",
      "Sony 20 Bit",
      "Cambridge 32 Bit Dual",
      "Saitek 11 Bit",
      "MemorexO1 32 Bit",
      "Samsung 16 and 20 Bit",
    ]);
    const freshNames = supportedHubProtocolNames({ Protocols: [] });
    assert.deepEqual(freshNames, [...BUILTIN_HUB_PROTOCOLS]);

    const samsungResult = catalogRows(ISSUE_243_SAMSUNG_PKG, freshNames);
    assert.equal(samsungResult.rows.length, 17);
    assert.equal(samsungResult.skipped.length, 0);
    assert.deepEqual(samsungResult.protocolsUsed, ["Samsung 16 and 20 Bit"]);
    assert.deepEqual(samsungResult.missingProtocols, []);
    assert.deepEqual(samsungResult.protocolsToAdd, []);

    const lgPkg = {
      schema_version: "0.2.0",
      resources: {
        global_language_commands: [
          { Name: "PowerToggle", KeyCode: "G:Toshiba 32 Bit:(0x20DF10EF)(Repeat)():3", ProtocolId: 2 },
          { Name: "VolumeUp", KeyCode: "G:Toshiba 32 Bit:(0x20DF40BF)(Repeat)():3", ProtocolId: 2 },
          { Name: "Unsupported", KeyCode: "G:RC6 Mode 0:()(0x1)():0", ProtocolId: 999 },
        ],
      },
    };
    const result = catalogRows(lgPkg, freshNames);
    assert.deepEqual(result.rows.map((r) => r.name), ["PowerToggle", "VolumeUp"]);
    assert.deepEqual(result.protocolsUsed, ["Toshiba 32 Bit"]);
    assert.deepEqual(result.missingProtocols, ["RC6 Mode 0"]);
  });

  it("imports all 19 Apple TV commands on a blank hub with no bundled protocols", () => {
    const result = catalogRows(APPLE_TV_4K_PKG, supportedHubProtocolNames({ Protocols: [] }));
    assert.equal(result.rows.length, 19);
    assert.equal(result.skipped.length, 0);
    assert.deepEqual(result.rows.map((r) => r.name).filter((n) => ["Pause", "Play", "Select"].includes(n)), ["Pause", "Play", "Select"]);
    assert.deepEqual(result.protocolsUsed, ["Cambridge 32 Bit Dual", "Toshiba 32 Bit"]);
    assert.deepEqual(result.missingProtocols, []);
    assert.deepEqual(result.protocolsToAdd, []);
  });

  it("merges ProtocolList entries with built-in protocols without duplicates and returns null on invalid input", () => {
    assert.deepEqual(
      supportedHubProtocolNames({ Protocols: [{ Name: "Custom Proto" }, { Name: "Toshiba 32 Bit" }] }),
      [
        "Custom Proto",
        "Toshiba 32 Bit",
        "Sony 15 Bit",
        "Sony 20 Bit",
        "Cambridge 32 Bit Dual",
        "Saitek 11 Bit",
        "MemorexO1 32 Bit",
        "Samsung 16 and 20 Bit",
      ],
    );
    assert.equal(supportedHubProtocolNames(null), null);
    assert.equal(supportedHubProtocolNames({}), null);
  });
});

describe("hubCatalogSupport (#289: an app newer than its hub)", () => {
  it("reads the hub's own catalogProtocols, else assumes by version", () => {
    assert.deepEqual(hubCatalogSupport(null), { builtin: [...LEGACY_BUILTIN_HUB_PROTOCOLS], bundled: false });
    assert.deepEqual(hubCatalogSupport({ version: "2.1.0" }), { builtin: ["Toshiba 32 Bit", "MemorexO1 32 Bit"], bundled: false });
    assert.deepEqual(hubCatalogSupport({ version: "2.5.0" }), { builtin: [...BUILTIN_HUB_PROTOCOLS], bundled: true });
    assert.deepEqual(hubCatalogSupport({ version: "10.0.1" }), { builtin: [...BUILTIN_HUB_PROTOCOLS], bundled: true });
    assert.deepEqual(
      hubCatalogSupport({ version: "2.6.0", catalogProtocols: { bundled: true, builtin: ["Toshiba 32 Bit", "New 12 Bit", 7] } }),
      { builtin: ["Toshiba 32 Bit", "New 12 Bit"], bundled: true },
    );
  });

  it("does not promise his 17 Samsung KeyCodes to a hub that can't add the protocol", () => {
    const oldHub = hubCatalogSupport({ version: "2.1.0" });
    const result = catalogRows(ISSUE_243_SAMSUNG_PKG, supportedHubProtocolNames({ Protocols: [] }, oldHub.builtin), { bundled: oldHub.bundled });
    assert.equal(result.rows.length, 0);
    assert.deepEqual(result.missingProtocols, ["Samsung 16 and 20 Bit"]);
    assert.deepEqual(result.updateHubProtocols, ["Samsung 16 and 20 Bit"]);
    assert.match(describeCatalogRows(result), /^0 importable · 17 skipped · missing on hub: Samsung 16 and 20 Bit$/);
    const hint = missingProtocolsHint(result);
    assert.match(hint, /too old to add Samsung 16 and 20 Bit\. Update the hub's software/);
    assert.doesNotMatch(hint, /malformed|raw/i);

    const newHub = hubCatalogSupport({ version: "2.5.0" });
    const ok = catalogRows(ISSUE_243_SAMSUNG_PKG, supportedHubProtocolNames({ Protocols: [] }, newHub.builtin), { bundled: newHub.bundled });
    assert.equal(ok.rows.length, 17);
    assert.deepEqual(ok.updateHubProtocols, []);
  });

  it("keeps bundled protocols away from a hub that takes none", () => {
    const pkg = {
      schema_version: "0.2.0",
      resources: {
        global_language_commands: [{ Name: "Power", KeyCode: "G:Fixture Custom 24 Bit:()(0x123456)():3", ProtocolId: 777 }],
        protocols: [VALID_BUNDLED_PROTOCOL],
      },
    };
    const old = catalogRows(pkg, [...LEGACY_BUILTIN_HUB_PROTOCOLS], { bundled: false });
    assert.equal(old.rows.length, 0);
    assert.deepEqual(old.protocolsToAdd, []);
    assert.deepEqual(old.updateHubProtocols, ["Fixture Custom 24 Bit"]);
    assert.equal(catalogRows(pkg, [...LEGACY_BUILTIN_HUB_PROTOCOLS]).rows.length, 1);
  });
});

describe("missingProtocolsHint with the exporter's protocol_fetch note (#285)", () => {
  const arcam = (note) => catalogRows({
    schema_version: "0.2.0",
    resources: {
      global_language_commands: [{ Name: "Power", KeyCode: "G:Philips RC5 13 Bit Toggle:(0x10C)()():3", ProtocolId: 41 }],
      protocols: [],
      ...(note ? { protocol_fetch: note } : {}),
    },
  }, [...BUILTIN_HUB_PROTOCOLS]);

  it("names the protocol and says Logitech didn't provide it, never pointing elsewhere", () => {
    const hint = missingProtocolsHint(arcam({
      status: "ok",
      detail: "4 protocol records on the account",
      account_add: { status: "ok", detail: "3 ProtocolList read(s) with the device on the account" },
    }));
    assert.equal(hint, "This hub doesn't have the IR protocol Philips RC5 13 Bit Toggle, so it can't send those commands. " +
      "Logitech didn't provide it for this device, even with the device added to your Logitech account.");
    assert.doesNotMatch(hint, /IRDB|Flipper|[Ll]earn/);
  });

  it("names the account step when it wasn't allowed, and a missing hub plainly", () => {
    assert.equal(
      missingProtocolsHint(arcam({ status: "ok", detail: "", account_add: { status: "declined", detail: "" } })),
      "This hub doesn't have the IR protocol Philips RC5 13 Bit Toggle, so it can't send those commands. " +
        "It isn't on your Logitech account. Download the device again and allow Melodious to briefly add it to your " +
        "Logitech account; the protocol comes with it.",
    );
    assert.equal(
      missingProtocolsHint(arcam({ status: "ok", detail: "", account_add: { status: "no-hub", detail: "" } })),
      "This hub doesn't have the IR protocol Philips RC5 13 Bit Toggle, so it can't send those commands. " +
        "Your Logitech account has no Harmony hub or remote registered, and Logitech only adds devices to an account " +
        "that has one, so it can't provide it. Nothing was added to your account.",
    );
  });

  it("says why when the add or the fetch failed", () => {
    assert.match(
      missingProtocolsHint(arcam({ status: "ok", detail: "", account_add: { status: "failed", detail: "Logitech didn't add the device to the account: HTTP 400" } })),
      /Logitech didn't provide it \(Logitech didn't add the device to the account: HTTP 400\)\.$/,
    );
    assert.match(missingProtocolsHint(arcam({ status: "failed", detail: "HTTP 500" })), /Logitech didn't provide it \(HTTP 500\)\.$/);
  });

  it("asks for a fresh download when the package predates fetching protocols with the device", () => {
    for (const note of [null, { status: "ok", detail: "3 protocol records on the account" }]) {
      const hint = missingProtocolsHint(arcam(note));
      assert.match(hint, /downloaded before Melodious fetched IR protocols along with the device\. Download the device from the Logitech catalog again and the protocol comes with it\.$/);
      assert.doesNotMatch(hint, /IRDB|Flipper|[Ll]earn/);
    }
    assert.equal(missingProtocolsHint(arcam(null)), missingProtocolsHint(["Philips RC5 13 Bit Toggle"]));
  });
});
