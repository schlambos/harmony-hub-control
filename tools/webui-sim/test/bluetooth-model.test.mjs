import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import {
  BT_TYPES,
  BT_HARMONY_DEVICE_TYPES,
  BT_HARMONY_FIXED_NAMES,
  BT_XGIMI_HARMONY_FIXED_NAMES,
  QUICK_KEYS,
  TV_KEYS,
  canBeHarmonyDevice,
  btHarmonyCommandValue,
  planBtHarmonyCommands,
  btTypeLabel,
  isAllowedBtType,
  isAllowedBtHarmonyType,
  isValidBtAddr,
  normalizeBtAddr,
  isValidBtPin,
  isValidBtName,
  isValidStoreId,
  isValidLabel,
  isValidScript,
  clampScanTimeout,
  clampGapMs,
  clampPressMs,
  parseBtInventory,
  normalizeBtCall,
  parseTextStatus,
} from "../public/js/views/bluetooth-model.js";

describe("isValidBtAddr", () => {
  it("accepts a canonical MAC", () => {
    assert.equal(isValidBtAddr("AA:BB:CC:DD:EE:FF"), true);
    assert.equal(isValidBtAddr("00:1a:7d:da:71:13"), true);
  });
  it("rejects wrong length, separators, and non-hex", () => {
    assert.equal(isValidBtAddr("AABBCCDDEEFF"), false);
    assert.equal(isValidBtAddr("AA-BB-CC-DD-EE-FF"), false);
    assert.equal(isValidBtAddr("AA:BB:CC:DD:EE:FG"), false);
    assert.equal(isValidBtAddr(""), false);
    assert.equal(isValidBtAddr("AA:BB:CC:DD:EE:F"), false);
    assert.equal(isValidBtAddr(null), false);
  });
});

describe("normalizeBtAddr", () => {
  it("trims and upper-cases", () => {
    assert.equal(normalizeBtAddr("  aa:bb:cc:dd:ee:ff "), "AA:BB:CC:DD:EE:FF");
    assert.equal(normalizeBtAddr(undefined), "");
  });
});

describe("isValidBtPin", () => {
  it("allows empty and up to 16 digits", () => {
    assert.equal(isValidBtPin(""), true);
    assert.equal(isValidBtPin("0000"), true);
    assert.equal(isValidBtPin("1234567890123456"), true);
  });
  it("rejects non-digits and over 16 chars", () => {
    assert.equal(isValidBtPin("12a4"), false);
    assert.equal(isValidBtPin("12345678901234567"), false);
  });
});

describe("isValidBtName", () => {
  it("accepts 1..48 of letters, digits, space, . _ -", () => {
    assert.equal(isValidBtName("Harmony Keyboard"), true);
    assert.equal(isValidBtName("Hub-2.1_x"), true);
    assert.equal(isValidBtName("a".repeat(48)), true);
  });
  it("rejects empty, >48, and punctuation", () => {
    assert.equal(isValidBtName(""), false);
    assert.equal(isValidBtName("a".repeat(49)), false);
    assert.equal(isValidBtName("bad/name"), false);
    assert.equal(isValidBtName("bad;name"), false);
  });
});

describe("isAllowedBtType / BT_TYPES", () => {
  it("accepts exactly the six hub profiles", () => {
    for (const t of ["fire", "btkeyboard", "btkeyboard-xgimi", "btkeyboard-nexus", "ps3", "wii"]) {
      assert.equal(isAllowedBtType(t), true);
    }
    assert.equal(isAllowedBtType("mouse"), false);
    assert.equal(isAllowedBtType(""), false);
  });
  it("labels every type and resolves unknown to itself", () => {
    for (const t of BT_TYPES) assert.ok(btTypeLabel(t.value).length > 0);
    assert.equal(btTypeLabel("mystery"), "mystery");
  });
});

describe("isValidStoreId", () => {
  it("accepts 1..36 of [A-Za-z0-9_-]", () => {
    assert.equal(isValidStoreId("bt_123_4"), true);
    assert.equal(isValidStoreId("a".repeat(36)), true);
  });
  it("rejects empty, >36, and symbols", () => {
    assert.equal(isValidStoreId(""), false);
    assert.equal(isValidStoreId("a".repeat(37)), false);
    assert.equal(isValidStoreId("bad id"), false);
    assert.equal(isValidStoreId("bad/id"), false);
  });
});

describe("isValidLabel", () => {
  it("accepts normal names", () => {
    assert.equal(isValidLabel("Living room TV"), true);
    assert.equal(isValidLabel("Power On"), true);
  });
  it("rejects empty, control chars, quote, backslash", () => {
    assert.equal(isValidLabel(""), false);
    assert.equal(isValidLabel("bad\u0001name"), false);
    assert.equal(isValidLabel("bad\u007fname"), false);
    assert.equal(isValidLabel('bad"name'), false);
    assert.equal(isValidLabel("bad\\name"), false);
  });
});

describe("isValidScript", () => {
  it("accepts printable text with newline/tab/CR", () => {
    assert.equal(isValidScript("TEXT hello\nWAIT 300\nKEY enter"), true);
    assert.equal(isValidScript("a\tb\rc"), true);
  });
  it("rejects empty, >=2048, and stray control chars", () => {
    assert.equal(isValidScript(""), false);
    assert.equal(isValidScript("a".repeat(2048)), false);
    assert.equal(isValidScript("a".repeat(2047)), true);
    assert.equal(isValidScript("bad\u0000script"), false);
    assert.equal(isValidScript("bad\u007fscript"), false);
  });
});

describe("clampScanTimeout", () => {
  it("clamps to 1..20 with default 2", () => {
    assert.equal(clampScanTimeout("8"), 8);
    assert.equal(clampScanTimeout("0"), 1);
    assert.equal(clampScanTimeout("-3"), 1);
    assert.equal(clampScanTimeout("99"), 20);
    assert.equal(clampScanTimeout("abc"), 2);
    assert.equal(clampScanTimeout(""), 2);
  });
});

describe("clampGapMs", () => {
  it("resets below 15 to the default 35 and caps at 5000 (matches hub)", () => {
    assert.equal(clampGapMs("35"), 35);
    assert.equal(clampGapMs("15"), 15);
    assert.equal(clampGapMs("1"), 35);
    assert.equal(clampGapMs("-5"), 35);
    assert.equal(clampGapMs("5000"), 5000);
    assert.equal(clampGapMs("99999"), 5000);
    assert.equal(clampGapMs("nope"), 35);
  });
});

describe("clampPressMs", () => {
  it("defaults to 5 and clamps to 5..500", () => {
    assert.equal(clampPressMs("120"), 120);
    assert.equal(clampPressMs("5"), 5);
    assert.equal(clampPressMs("1"), 5);
    assert.equal(clampPressMs("-5"), 5);
    assert.equal(clampPressMs("500"), 500);
    assert.equal(clampPressMs("9999"), 500);
    assert.equal(clampPressMs("nope"), 5);
    assert.equal(clampPressMs(undefined), 5);
  });
});

describe("parseBtInventory", () => {
  it("normalizes a populated store", () => {
    const text = JSON.stringify({
      version: 1,
      devices: [
        {
          id: "bt_1_2",
          name: "Shield",
          type: "btkeyboard",
          harmonyType: "Projector",
          bdaddr: "AA:BB:CC:DD:EE:FF",
          pressMs: 120,
          commands: [
            { name: "Open YT", delayMs: 40, script: "TEXT youtube\nKEY enter" },
            { name: "Deleted but referenced", retained: true, script: "KEY enter" },
            { name: "bad", delayMs: 5, script: "" },
          ],
        },
      ],
    });
    const inv = parseBtInventory(text);
    assert.equal(inv.length, 1);
    assert.equal(inv[0].id, "bt_1_2");
    assert.equal(inv[0].harmonyType, "Projector");
    assert.equal(inv[0].commands.length, 1);
    assert.equal(isAllowedBtHarmonyType("Projector"), true);
    assert.equal(isAllowedBtHarmonyType("Bogus"), false);
    assert.ok(BT_HARMONY_DEVICE_TYPES.some((t) => t.value === "Projector"));
    assert.equal(inv[0].commands[0].name, "Open YT");
    assert.equal(inv[0].commands[0].delayMs, 40);
    assert.equal(inv[0].pressMs, 120);
  });

  it("defaults pressMs to 5 and clamps it into 5..500", () => {
    const inv = parseBtInventory(JSON.stringify({ devices: [
      { id: "bt_1", name: "Old", type: "btkeyboard" },
      { id: "bt_2", name: "Wild", type: "btkeyboard", pressMs: 9999 },
      { id: "bt_3", name: "Low", type: "btkeyboard", pressMs: 1 },
    ] }));
    assert.deepEqual(inv.map((d) => d.pressMs), [5, 500, 5]);
  });
});

describe("btkeyboard-xgimi profile", () => {
  it("defaults harmonyType to Projector and mirrors BT_XGIMI_HARMONY_COMMANDS", () => {
    const inv = parseBtInventory(JSON.stringify({
      devices: [{ id: "bt_1_9", name: "XGIMI", type: "btkeyboard-xgimi", bdaddr: "AA:BB:CC:DD:EE:FF" }],
    }));
    assert.equal(inv[0].harmonyType, "Projector");

    const source = readFileSync(new URL("../../../payload/source/codex_webui.c", import.meta.url), "utf8");
    const start = source.indexOf("} BT_XGIMI_HARMONY_COMMANDS[] = {");
    const end = source.indexOf("};", start);
    const block = source.slice(start, end);
    const cNames = [...block.matchAll(/\{"([^"]+)",\s*"[^"]+"\}/g)].map((m) => m[1]);
    assert.deepEqual(BT_XGIMI_HARMONY_FIXED_NAMES, cNames);

    const plan = planBtHarmonyCommands({
      id: "bt_1730000000_99",
      name: "XGIMI Projector",
      type: "btkeyboard-xgimi",
      harmony: true,
      commands: [{ name: "Autofocus", delayMs: 35, script: "KEY f11" }],
    }, { Commands: [] });
    assert.equal(plan.items[0].harmonyName, "Autofocus Saved");
    assert.equal(plan.items[0].renamed, true);
  });
});

describe("parseBtInventory extra", () => {

  it("reads the Harmony device flag strictly", () => {
    const inv = parseBtInventory(JSON.stringify({ devices: [
      { id: "bt_1_2", name: "Box", type: "btkeyboard", harmony: true },
      { id: "bt_1_3", name: "Other", type: "btkeyboard", harmony: "yes" },
      { id: "bt_1_4", name: "Old" },
    ] }));
    assert.deepEqual(inv.map((d) => d.harmony), [true, false, false]);
  });

  it("returns [] for the seeded-empty store and for garbage", () => {
    assert.deepEqual(parseBtInventory('{"version":1,"devices":[]}'), []);
    assert.deepEqual(parseBtInventory("not json"), []);
    assert.deepEqual(parseBtInventory(""), []);
  });

  it("clamps delayMs and drops entries missing id/name", () => {
    const text = JSON.stringify({
      devices: [
        { id: "x", name: "ok", commands: [{ name: "c", delayMs: 1, script: "KEY a" }] },
        { id: "", name: "no-id" },
        { id: "y", name: "" },
      ],
    });
    const inv = parseBtInventory(text);
    assert.equal(inv.length, 1);
    assert.equal(inv[0].commands[0].delayMs, 35);
  });
});

describe("normalizeBtCall", () => {
  it("reads responseRaw from the real hub", () => {
    const r = normalizeBtCall({ ok: true, action: "status", connected: true, detectedAddress: "AA:BB:CC:DD:EE:FF", responseRaw: "Connections: ..." });
    assert.equal(r.connected, true);
    assert.equal(r.detectedAddress, "AA:BB:CC:DD:EE:FF");
    assert.equal(r.raw, "Connections: ...");
  });
  it("falls back to the sim stub's reply field", () => {
    const r = normalizeBtCall({ ok: true, action: "scan", reply: "sim stub: no bluetooth hardware" });
    assert.equal(r.connected, false);
    assert.equal(r.raw, "sim stub: no bluetooth hardware");
  });
  it("treats connected strictly and defaults missing fields", () => {
    const r = normalizeBtCall({ connected: "true" });
    assert.equal(r.connected, false);
    assert.equal(r.raw, "");
    assert.equal(r.nativeCode, null);
    assert.deepEqual(normalizeBtCall(null), { action: "", cmd: "", connected: false, detectedAddress: "", nativeCode: null, error: "", raw: "" });
  });
  it("captures nativeCode when present", () => {
    assert.equal(normalizeBtCall({ nativeCode: 200 }).nativeCode, 200);
  });
});

describe("parseTextStatus", () => {
  it("marks live only for a running runtime in listening state", () => {
    const live = parseTextStatus({ runtime: true, state: "listening", target: "AA:BB:CC:DD:EE:FF", sent: 5, skipped: 1 });
    assert.equal(live.runtime, true);
    assert.equal(live.live, true);
    assert.equal(live.sent, 5);
    assert.equal(live.target, "AA:BB:CC:DD:EE:FF");
    assert.equal(parseTextStatus({ runtime: true, state: "no_target" }).live, false);
    assert.equal(parseTextStatus({ runtime: false, state: "listening" }).live, false);
  });
  it("reads the sim/missing shapes honestly", () => {
    const sim = parseTextStatus({ ok: true, state: "sim", detail: "SIMULATED HUB — no Bluetooth FIFO runtime", sent: 0, skipped: 0 });
    assert.equal(sim.runtime, false);
    assert.equal(sim.live, false);
    assert.equal(sim.state, "sim");
    assert.ok(sim.error.includes("SIMULATED HUB"));
    const missing = parseTextStatus({ ok: true, runtime: false, state: "missing", error: "Bluetooth FIFO runtime is not running" });
    assert.equal(missing.live, false);
    assert.ok(missing.error.includes("not running"));
  });
});

describe("QUICK_KEYS", () => {
  it("uses only hub-recognized key codes", () => {
    const known = new Set([
      "directionup", "directiondown", "directionleft", "directionright",
      "enter", "escape", "menu", "home", "backspace", "space", "tab", "delete",
      "pageup", "pagedown", "insert", "end",
      "achome", "acback", "acmenu", "acsearch", "acguide", "acinfo",
      "acsettings", "acexit", "acvoice", "acpanel",
      "number1", "number2", "number3", "number4", "number5",
      "number6", "number7", "number8", "number9", "number0",
      "ctrll", "alttab", "altf4", "ctrlaltdelete",
    ]);
    for (const k of QUICK_KEYS) {
      assert.ok(known.has(k.code), `unexpected key code: ${k.code}`);
      assert.ok(k.label.length > 0);
    }
  });
});

describe("TV_KEYS", () => {
  it("uses exactly the consumer key names the hub knows", () => {
    // bt_consumer_usage() in codex_webui.c is the source of truth.
    const source = readFileSync(new URL("../../../payload/source/webui/routes_bt.c", import.meta.url), "utf8");
    const body = source.slice(source.indexOf("static int bt_consumer_usage("));
    const table = body.slice(0, body.indexOf("};"));
    const hubNames = new Set([...table.matchAll(/\{"([a-z]+)", 0x[0-9a-f]+\}/g)].map((m) => m[1]));
    assert.ok(hubNames.size >= 15, "parsed the hub's consumer key table");
    const codes = TV_KEYS.map((k) => k.code);
    assert.equal(new Set(codes).size, codes.length, "no duplicate keys");
    for (const k of TV_KEYS) {
      assert.ok(hubNames.has(k.code), `hub does not know ${k.code}`);
      assert.ok(k.label.length > 0);
    }
    for (const required of ["select", "playpause", "volumeup", "volumedown", "mute", "channelup"]) {
      assert.ok(codes.includes(required), `missing ${required}`);
    }
  });

  it("does not shadow a keyboard key code", () => {
    const quick = new Set(QUICK_KEYS.map((k) => k.code));
    for (const k of TV_KEYS) assert.ok(!quick.has(k.code), `${k.code} is also a keyboard key`);
  });
});

describe("canBeHarmonyDevice", () => {
  it("allows Standard keyboard and XGIMI Projector profiles", () => {
    assert.equal(canBeHarmonyDevice({ type: "btkeyboard" }), true);
    assert.equal(canBeHarmonyDevice({ type: "btkeyboard-xgimi" }), true);
    for (const type of ["btkeyboard-nexus", "fire", "ps3", "wii", "", undefined]) {
      assert.equal(canBeHarmonyDevice({ type }), false, String(type));
    }
  });
});

describe("BT_HARMONY_FIXED_NAMES & planBtHarmonyCommands (#114)", () => {
  it("mirrors BT_HARMONY_COMMANDS in codex_webui.c", () => {
    const source = readFileSync(new URL("../../../payload/source/webui/routes_bt.c", import.meta.url), "utf8");
    const start = source.indexOf("} BT_HARMONY_COMMANDS[] = {");
    const end = source.indexOf("};", start);
    const block = source.slice(start, end);
    const cNames = [...block.matchAll(/\{"([^"]+)",\s*"[^"]+"\}/g)].map((m) => m[1]);
    assert.deepEqual(BT_HARMONY_FIXED_NAMES, cNames);
  });

  it("encodes saved command values as saved<hex> up to 45 UTF-8 bytes and savedh<hash><len> above", () => {
    assert.equal(btHarmonyCommandValue("Wake and Sign In"), "saved57616b6520616e64205369676e20496e");
    assert.equal(btHarmonyCommandValue("Déverrouiller"), "saved44c3a9766572726f75696c6c6572");
    const overlong = "Wake Laptop And Enter Sign In Password On Lock Screen Now";
    const hashed = btHarmonyCommandValue(overlong);
    assert.match(hashed, /^savedh[0-9a-f]{20}$/);
    assert.ok(hashed.length <= 96);
  });

  it("plans spaced, accented, clashing, over-long, duplicate, and unpublishable saved commands", () => {
    const overlong1 = "Wake Laptop And Enter Sign In Password On Lock Screen Now";
    const overlong2 = "Wake Laptop And Enter Sign In Password On Lock Screen Later";
    const dev = {
      id: "bt_1730000000_42",
      name: "Work Laptop",
      type: "btkeyboard",
      harmony: true,
      commands: [
        { name: "Wake and Sign In", delayMs: 35, script: "KEY escape" },
        { name: "Déverrouiller Café", delayMs: 35, script: "KEY escape" },
        { name: "De\u0301tente", delayMs: 35, script: "KEY escape" },
        { name: "Straße & Cœur", delayMs: 35, script: "KEY escape" },
        { name: "Home", delayMs: 35, script: "KEY escape" },
        { name: "poweron", delayMs: 35, script: "KEY escape" },
        { name: overlong1, delayMs: 35, script: "KEY escape" },
        { name: overlong2, delayMs: 35, script: "KEY escape" },
        { name: "Café", delayMs: 35, script: "KEY escape" },
        { name: "Cafe", delayMs: 35, script: "KEY escape" },
        { name: "!!!", delayMs: 35, script: "KEY escape" },
        { name: "日本語", delayMs: 35, script: "KEY escape" },
      ],
    };
    const plan = planBtHarmonyCommands(dev);
    const byName = new Map(plan.items.map((item) => [item.name, item]));
    assert.equal(byName.get("Wake and Sign In").status, "published");
    assert.equal(byName.get("Wake and Sign In").harmonyName, "Wake and Sign In");
    assert.equal(byName.get("Wake and Sign In").renamed, false);

    assert.equal(byName.get("Déverrouiller Café").harmonyName, "Deverrouiller Cafe");
    assert.equal(byName.get("Déverrouiller Café").renamed, true);
    assert.equal(byName.get("De\u0301tente").harmonyName, "Detente");
    assert.equal(byName.get("Straße & Cœur").harmonyName, "Strasse Coeur");

    assert.equal(byName.get("Home").harmonyName, "Home Saved");
    assert.equal(byName.get("Home").renamed, true);
    assert.match(byName.get("Home").reason, /Home/);
    assert.equal(byName.get("poweron").harmonyName, "poweron Saved");

    assert.equal(byName.get(overlong1).harmonyName, "Wake Laptop And Enter Sign In Password On Lock S");
    assert.equal(byName.get(overlong2).harmonyName, "Wake Laptop And Enter Sign In Password On Lock 2");
    assert.equal(byName.get("Café").harmonyName, "Cafe");
    assert.equal(byName.get("Cafe").harmonyName, "Cafe 2");

    assert.equal(byName.get("!!!").status, "unpublished");
    assert.equal(byName.get("!!!").harmonyName, null);
    assert.ok(byName.get("!!!").reason.length > 0);
    assert.equal(byName.get("日本語").status, "unpublished");
    assert.equal(plan.published.length, 10);
    assert.equal(plan.unpublished.length, 2);
  });

  it("flags pending commands and retained deleted commands against the live Harmony DeviceList entry", () => {
    const dev = {
      id: "bt_1730000000_42",
      name: "Work Laptop",
      type: "btkeyboard",
      harmony: true,
      commands: [
        { name: "Wake and Sign In", delayMs: 35, script: "KEY escape" },
        { name: "New Script", delayMs: 35, script: "KEY enter" },
      ],
    };
    const harmonyEntry = {
      Device: {
        "Id-": 39000050,
        AutoDetectedDevice: { Id: "melodious-bt-39000050" },
        Tokens: { Parameters: [{ Key: "{d}", Value: "bt_1730000000_42" }] },
      },
      Commands: [
        { Name: "Home", Parameters: [{ Key: "{c}", Value: "tvhome" }] },
        { Name: "Wake and Sign In", Parameters: [{ Key: "{c}", Value: btHarmonyCommandValue("Wake and Sign In") }] },
        { Name: "Old Deleted Script", Parameters: [{ Key: "{c}", Value: btHarmonyCommandValue("Old Deleted Script") }] },
      ],
    };
    const plan = planBtHarmonyCommands(dev, harmonyEntry);
    const byName = new Map(plan.items.map((item) => [item.name, item]));
    assert.equal(byName.get("Wake and Sign In").status, "published");
    assert.equal(byName.get("New Script").status, "pending");
    assert.deepEqual(plan.retainedCommands, ["Old Deleted Script"]);
  });
});
