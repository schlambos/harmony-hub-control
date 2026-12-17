import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  BUNDLE_FILES,
  CLOUD_DISABLE_VALUES,
  CLOUD_ENABLE_VALUES,
  IMPORT_LABELS,
  MAX_IMPORT_BODY,
  MAX_REQUEST_BODY,
  REQUEST_WARN_BYTES,
  RESOURCES,
  describeRestore,
  encodedImportSize,
  exportHref,
  formatBytes,
  preflightImport,
  rawImportTarget,
  utf8ByteLength,
  validateImportPayload,
} from "../public/js/views/backup-model.js";

/* Payload shapes mirror the real exports — no secrets, minimal records. */
const BUNDLE_V2 = JSON.stringify({
  format: "harmony-owner-bundle-v2",
  files: { "DeviceList.json": "{\"DevicesWithFeatures\":[]}" },
});
const BUNDLE_V1 = "{\"format\":\"harmony-owner-bundle-v1\",\"DeviceList.json\":\"{\\\"DevicesWithFeatures\\\":[]}\"}";

describe("validateImportPayload — bundle", () => {
  it("accepts v1 and v2 owner bundles", () => {
    assert.deepEqual(validateImportPayload("bundle", BUNDLE_V2), { ok: true });
    assert.deepEqual(validateImportPayload("bundle", BUNDLE_V1), { ok: true });
  });

  it("accepts surrounding whitespace like trim_payload", () => {
    assert.deepEqual(validateImportPayload("bundle", `  ${BUNDLE_V2}\n`), { ok: true });
  });

  it("rejects a bundle without DeviceList.json", () => {
    const result = validateImportPayload("bundle", '{"format":"harmony-owner-bundle-v2"}');
    assert.equal(result.ok, false);
    assert.match(result.message, /harmony-owner-bundle-v1, v2 or v3/);
  });

  it("rejects non-object bundles", () => {
    assert.equal(validateImportPayload("bundle", '["DeviceList.json"]').ok, false);
  });

  it("rejects empty payload", () => {
    const result = validateImportPayload("bundle", "   ");
    assert.equal(result.ok, false);
    assert.equal(result.message, "Import payload is empty.");
  });
});

describe("validateImportPayload — bundle cloud-blocker guard", () => {
  /* The hub's handle_import_bundle skips an absent/empty cloud-blocker.conf
     and preserves the current state, so a bundle without the key is safe. */
  it("accepts a v2 bundle with no cloud-blocker.conf key", () => {
    const bundle = JSON.stringify({
      format: "harmony-owner-bundle-v2",
      files: { "DeviceList.json": "{\"DevicesWithFeatures\":[]}" },
    });
    assert.deepEqual(validateImportPayload("bundle", bundle), { ok: true });
  });

  it("accepts a v1 bundle with no cloud-blocker.conf key", () => {
    const bundle = '{"format":"harmony-owner-bundle-v1","DeviceList.json":"{\\\"DevicesWithFeatures\\\":[]}"}';
    assert.deepEqual(validateImportPayload("bundle", bundle), { ok: true });
  });

  it("accepts a bundle with an empty cloud-blocker.conf value", () => {
    const bundle = JSON.stringify({
      format: "harmony-owner-bundle-v2",
      files: { "DeviceList.json": "{\"DevicesWithFeatures\":[]}" },
      "cloud-blocker.conf": "",
    });
    assert.deepEqual(validateImportPayload("bundle", bundle), { ok: true });
  });

  for (const value of ["1", "on", "true", "enabled"]) {
    it(`accepts a bundle with cloud-blocker.conf set to ${JSON.stringify(value)}`, () => {
      const bundle = JSON.stringify({
        format: "harmony-owner-bundle-v2",
        files: { "DeviceList.json": "{\"DevicesWithFeatures\":[]}" },
        "cloud-blocker.conf": value,
      });
      assert.deepEqual(validateImportPayload("bundle", bundle), { ok: true });
    });
  }

  it("accepts enable values with surrounding whitespace and trailing newline (hub trim)", () => {
    const bundle = JSON.stringify({
      format: "harmony-owner-bundle-v2",
      files: { "DeviceList.json": "{\"DevicesWithFeatures\":[]}" },
      "cloud-blocker.conf": "  Enabled\n",
    });
    assert.deepEqual(validateImportPayload("bundle", bundle), { ok: true });
  });

  for (const value of ["0", "off", "false", "disabled", "allow", "allowed"]) {
    it(`rejects a bundle with cloud-blocker.conf set to ${JSON.stringify(value)}`, () => {
      const bundle = JSON.stringify({
        format: "harmony-owner-bundle-v2",
        files: { "DeviceList.json": "{\"DevicesWithFeatures\":[]}" },
        "cloud-blocker.conf": value,
      });
      const result = validateImportPayload("bundle", bundle);
      assert.equal(result.ok, false);
      assert.match(result.message, /cannot be disabled/);
      assert.match(result.message, new RegExp(`\\b${value}\\b`));
    });
  }

  it("rejects a disable value with surrounding whitespace and trailing newline", () => {
    const bundle = JSON.stringify({
      format: "harmony-owner-bundle-v2",
      files: { "DeviceList.json": "{\"DevicesWithFeatures\":[]}" },
      "cloud-blocker.conf": "  off\n",
    });
    const result = validateImportPayload("bundle", bundle);
    assert.equal(result.ok, false);
    assert.match(result.message, /cannot be disabled/);
  });

  it("rejects an unknown cloud-blocker.conf value", () => {
    const bundle = JSON.stringify({
      format: "harmony-owner-bundle-v2",
      files: { "DeviceList.json": "{\"DevicesWithFeatures\":[]}" },
      "cloud-blocker.conf": "maybe",
    });
    const result = validateImportPayload("bundle", bundle);
    assert.equal(result.ok, false);
    assert.match(result.message, /unknown cloud-blocker\.conf value/);
  });

  it("rejects a disable value embedded in a v1-style flat bundle", () => {
    const bundle = JSON.stringify({
      format: "harmony-owner-bundle-v1",
      "DeviceList.json": "{\"DevicesWithFeatures\":[]}",
      "cloud-blocker.conf": "0",
    });
    const result = validateImportPayload("bundle", bundle);
    assert.equal(result.ok, false);
    assert.match(result.message, /cannot be disabled/);
  });

  it("exposes exactly the disable values", () => {
    assert.deepEqual(CLOUD_DISABLE_VALUES, ["0", "off", "false", "disabled", "allow", "allowed"]);
  });

  it("preflight surfaces the cloud-blocker rejection as an error", () => {
    const bundle = JSON.stringify({
      format: "harmony-owner-bundle-v2",
      files: { "DeviceList.json": "{\"DevicesWithFeatures\":[]}" },
      "cloud-blocker.conf": "0",
    });
    const result = preflightImport("bundle", bundle);
    assert.equal(result.valid, false);
    assert.equal(result.level, "error");
    assert.match(result.message, /cannot be disabled/);
  });
});

describe("validateImportPayload — resource targets", () => {
  const cases = [
    ["devices", '{"DevicesWithFeatures":[]}', "DeviceList import must contain DevicesWithFeatures."],
    ["functions", '{"FunctionMaps":[]}', "FunctionList import must contain FunctionMaps."],
    ["protocols", '{"Protocols":[]}', "ProtocolList import must contain Protocols."],
    ["activities", '{"Activities":[]}', "ActivityList import must contain Activities."],
    ["maps", '{"ButtonMaps":[]}', "MapList import must contain ButtonMaps."],
  ];

  for (const [target, valid, expectedMessage] of cases) {
    it(`accepts a valid ${target} payload`, () => {
      assert.deepEqual(validateImportPayload(target, valid), { ok: true });
    });

    it(`rejects ${target} missing its key with the hub's message`, () => {
      const result = validateImportPayload(target, '{"other":1}');
      assert.equal(result.ok, false);
      assert.equal(result.message, expectedMessage);
    });

    it(`rejects a ${target} JSON array as not an object`, () => {
      const result = validateImportPayload(target, "[]");
      assert.equal(result.ok, false);
      assert.equal(result.message, `${IMPORT_LABELS[target]} import must be a JSON object.`);
    });
  }

  it("accepts automation as any JSON object", () => {
    assert.deepEqual(validateImportPayload("automation", '{"anything":true}'), { ok: true });
  });

  it("rejects an unknown target", () => {
    const result = validateImportPayload("nope", "{}");
    assert.equal(result.ok, false);
    assert.match(result.message, /Unknown import target/);
  });
});

describe("validateImportPayload — mqtt / wifi / bluetooth", () => {
  it("accepts mqtt with broker and baseTopic", () => {
    assert.deepEqual(validateImportPayload("mqtt", '{"broker":{"host":"h"},"baseTopic":"t"}'), { ok: true });
  });

  it("rejects mqtt missing baseTopic", () => {
    const result = validateImportPayload("mqtt", '{"broker":{"host":"h"}}');
    assert.equal(result.message, "MQTT import must contain broker and baseTopic.");
  });

  it("accepts a wpa_supplicant network block", () => {
    assert.deepEqual(validateImportPayload("wifi", 'network={\n  ssid="x"\n}'), { ok: true });
  });

  it("rejects wifi without ssid", () => {
    const result = validateImportPayload("wifi", "network={\n}");
    assert.match(result.message, /network block and ssid/);
  });

  it("accepts bluetooth with a devices list", () => {
    assert.deepEqual(validateImportPayload("bluetooth", '{"devices":[]}'), { ok: true });
  });

  it("rejects bluetooth without devices", () => {
    assert.equal(validateImportPayload("bluetooth", '{"paired":[]}').ok, false);
  });
});

describe("validateImportPayload — cloud is enable-only", () => {
  it("exposes exactly the enable values", () => {
    assert.deepEqual(CLOUD_ENABLE_VALUES, ["1", "on", "true", "enabled"]);
  });

  for (const value of ["1", "on", "true", "enabled", "TRUE", " Enabled ", "1\n"]) {
    it(`accepts enable value ${JSON.stringify(value)}`, () => {
      assert.deepEqual(validateImportPayload("cloud", value), { ok: true });
    });
  }

  for (const value of ["0", "off", "false", "disabled", "allow", "allowed", "block"]) {
    it(`refuses disable/foreign value ${JSON.stringify(value)}`, () => {
      const result = validateImportPayload("cloud", value);
      assert.equal(result.ok, false);
      assert.match(result.message, /only enables the cloud blocker/);
    });
  }
});

describe("encodedImportSize", () => {
  it("matches the exact form-urlencoded body length", () => {
    assert.equal(encodedImportSize("cloud", "1"), "target=cloud&payload=1".length);
  });

  it("counts percent-encoding expansion", () => {
    assert.equal(encodedImportSize("cloud", "a b{1}"), "target=cloud&payload=a+b%7B1%7D".length);
  });

  it("counts multibyte UTF-8 payloads by byte, not char", () => {
    assert.equal(encodedImportSize("cloud", "é"), "target=cloud&payload=%C3%A9".length);
  });
});

describe("preflightImport levels", () => {
  it("reports ok for a small valid payload", () => {
    const result = preflightImport("devices", '{"DevicesWithFeatures":[]}');
    assert.equal(result.valid, true);
    assert.equal(result.level, "ok");
    assert.match(result.message, /1 MiB limit/);
  });

  it("warns near the 900 KB threshold", () => {
    const payload = `network={\nssid="${"x".repeat(950 * 1024)}"\n}`;
    const result = preflightImport("wifi", payload);
    assert.equal(result.valid, true);
    assert.equal(result.level, "warn");
    assert.ok(result.requestBytes >= REQUEST_WARN_BYTES);
    assert.ok(result.requestBytes <= MAX_REQUEST_BODY);
  });

  it("errors past the 1 MiB request body limit", () => {
    const payload = `{"DevicesWithFeatures":"${"x".repeat(1100 * 1024)}"}`;
    const result = preflightImport("devices", payload);
    assert.equal(result.valid, false);
    assert.equal(result.level, "error");
    assert.match(result.message, /over the hub's 1 MiB body limit/);
  });

  it("errors on shape before size", () => {
    const result = preflightImport("maps", '{"nope":1}');
    assert.equal(result.valid, false);
    assert.equal(result.level, "error");
    assert.match(result.message, /ButtonMaps/);
  });
});

describe("export surface mirrors the hub", () => {
  it("lists the eleven individual exports in hub order", () => {
    assert.deepEqual(
      RESOURCES.map((r) => r.target),
      ["devices", "functions", "protocols", "activities", "maps", "automation", "mqtt", "wifi", "cloud", "bluetooth", "restrictions"],
    );
  });

  it("lists the bundle manifest in send_bundle_download order", () => {
    assert.deepEqual(
      BUNDLE_FILES.map((f) => f.name),
      [
        "DeviceList.json", "FunctionList.json", "ProtocolList.json", "ActivityList.json",
        "MapList.json", "AutomationConfig.json", "mqtt-config.json", "wpa_supplicant.conf",
        "bt-devices.json", "activity-restrictions.json", "cloud-blocker.conf",
        "timezone.conf and ntp_servers.conf", "two_screen.conf and multi_remote.conf",
        "bthid_target and bthid_profile (Bluetooth keyboard target, same-hub only)",
        "usb_eth.conf (wired Ethernet settings, same-hub only)",
        "resources/ (remote settings, favourites, capabilities, backgrounds)",
        "androidtv/ (paired Android/Google TVs, same-hub only)",
        "webos/ (paired LG webOS TVs, same-hub only)",
        "account/ (Logitech-era account files)",
      ],
    );
    assert.deepEqual(BUNDLE_FILES.filter((f) => f.secret).map((f) => f.name), [
      "mqtt-config.json", "wpa_supplicant.conf",
      "androidtv/ (paired Android/Google TVs, same-hub only)",
      "webos/ (paired LG webOS TVs, same-hub only)",
      "account/ (Logitech-era account files)",
    ]);
    /* Web sign-in and key-only SSH settings are never in a bundle. */
    assert.ok(BUNDLE_FILES.every((f) => !f.name.includes("webui_auth") && !f.name.includes("ssh_key_only")));
  });

  it("builds same-origin export hrefs", () => {
    assert.equal(exportHref("bundle"), "/export/bundle");
    assert.equal(exportHref("devices"), "/export/devices");
  });

  it("labels every import target", () => {
    assert.equal(Object.keys(IMPORT_LABELS).length, 12);
    assert.equal(IMPORT_LABELS.devices, "DeviceList.json");
    assert.equal(IMPORT_LABELS.cloud, "cloud blocker setting");
  });
});

describe("formatBytes / utf8ByteLength", () => {
  it("formats human sizes", () => {
    assert.equal(formatBytes(0), "0 B");
    assert.equal(formatBytes(512), "512 B");
    assert.equal(formatBytes(1536), "1.5 KB");
    assert.equal(formatBytes(1048576), "1.00 MB");
  });

  it("counts UTF-8 bytes", () => {
    assert.equal(utf8ByteLength("é"), 2);
    assert.equal(utf8ByteLength(""), 0);
  });
});

describe("validateImportPayload — time restrictions", () => {
  const SAT_SUN = { days: ["sat", "sun"], start: "06:00", end: "09:00" };
  const file = (activities) => JSON.stringify({ version: 1, activities });
  const bundle = (restrictions) => JSON.stringify({
    format: "harmony-owner-bundle-v2",
    files: { "DeviceList.json": "{}", "activity-restrictions.json": restrictions },
  });

  it("accepts the hub's own export, empty or not", () => {
    assert.deepEqual(validateImportPayload("restrictions", file({})), { ok: true });
    assert.deepEqual(validateImportPayload("restrictions", file({ 100: [SAT_SUN], 200: [] })), { ok: true });
  });

  it("refuses what the hub refuses, naming the activity", () => {
    const message = (payload) => validateImportPayload("restrictions", payload).message;
    assert.equal(message("nope"), "Time restrictions import must be a JSON object.");
    assert.equal(message("{}"), "Time restrictions import must contain an activities object.");
    assert.equal(message(file({ abc: [SAT_SUN] })), "Time restrictions import has an activity id that isn't digits.");
    assert.equal(message(file({ 100: [{ days: [], start: "06:00", end: "09:00" }] })),
      "Activity 100: Pick at least one day for time 1.");
    const many = Object.fromEntries(Array.from({ length: 65 }, (_, i) => [String(i + 1), [SAT_SUN]]));
    assert.equal(message(file(many)), "Up to 64 activities can have time restrictions.");
  });

  it("checks a bundle's restrictions, and allows bundles without them", () => {
    assert.deepEqual(validateImportPayload("bundle", bundle(file({ 100: [SAT_SUN] }))), { ok: true });
    assert.deepEqual(validateImportPayload("bundle", BUNDLE_V2), { ok: true });
    assert.equal(validateImportPayload("bundle", bundle(file({ 100: [{ days: ["sat"], start: "7:00", end: "09:00" }] }))).message,
      "Activity 100: Time 1 needs a start and an end, as HH:MM.");
  });

  it("checks restrictions after a human editor expands the embedded JSON", () => {
    const expanded = JSON.stringify({
      format: "harmony-owner-bundle-v2",
      files: { "DeviceList.json": {}, "activity-restrictions.json": { version: 1, activities: [] } },
    }, null, 2);
    assert.equal(validateImportPayload("bundle", expanded).message,
      "Time restrictions import must contain an activities object.");
  });
});

describe("raw restore (model)", () => {
  const v3 = (hubId, files = {}) => JSON.stringify({
    format: "harmony-owner-bundle-v3", formatVersion: 3, source: { hubId },
    files: { "DeviceList.json": "{}", "bt-devices.json": "{}", "account/preferences": "{}", ...files },
  });

  it("takes every JSON target on the raw path, but not Wi-Fi or the cloud blocker", () => {
    for (const target of ["bundle", "devices", "functions", "protocols", "activities", "maps", "automation", "mqtt", "bluetooth", "restrictions"]) {
      assert.equal(rawImportTarget(target), true, target);
    }
    assert.equal(rawImportTarget("wifi"), false);
    assert.equal(rawImportTarget("cloud"), false);
  });

  it("measures a raw restore against 2 MiB and a form restore against 1 MiB", () => {
    const big = JSON.stringify({ format: "harmony-owner-bundle-v3", files: { "DeviceList.json": "{" + "a".repeat(1_200_000) + "}" } });
    assert.equal(preflightImport("bundle", big, { raw: true }).valid, true);
    assert.equal(preflightImport("bundle", big).valid, false, "URL-encoded it is over the form limit");
    assert.equal(MAX_IMPORT_BODY, 2 * 1024 * 1024);
  });

  it("tells the same hub, another hub and an older backup apart", () => {
    assert.equal(describeRestore(v3("1"), "1").relation, "same-hub");
    assert.equal(describeRestore(v3("2"), "1").relation, "other-hub");
    assert.equal(describeRestore(JSON.stringify({ format: "harmony-owner-bundle-v2", files: { "DeviceList.json": "{}" } }), "1").relation, "unknown");
    assert.equal(describeRestore(v3("2"), "").relation, "unknown", "no hub id to compare");
    assert.equal(describeRestore("not json", "1"), null);
  });

  it("reads a pretty bundle whose embedded JSON is expanded into objects", () => {
    const expanded = JSON.stringify({
      format: "harmony-owner-bundle-v3", formatVersion: 3, source: { hubId: "1" },
      files: {
        "DeviceList.json": { DevicesWithFeatures: [] },
        "bt-devices.json": { version: 1, devices: [] },
        "account/preferences": { mode: 3 },
      },
    }, null, 2);
    const plan = describeRestore(expanded, "1");
    assert.equal(plan.relation, "same-hub");
    assert.equal(plan.hasAccountFiles, true);
    assert.ok(plan.restore.includes("Bluetooth devices"));
    assert.ok(plan.restore.includes("Logitech account files"));
  });

  it("skips Bluetooth and Wi-Fi from another hub, and brings account files only when asked", () => {
    const other = describeRestore(v3("2"), "1");
    assert.ok(other.skip.some((t) => /^Wi-Fi/.test(t)));
    assert.ok(other.skip.some((t) => /^Bluetooth/.test(t)));
    assert.ok(other.skip.some((t) => /^Logitech account files/.test(t)));
    const asked = describeRestore(v3("2"), "1", { accounts: true });
    assert.ok(asked.restore.some((t) => /Logitech account files.*policymgr/.test(t)));
    const same = describeRestore(v3("1"), "1");
    assert.deepEqual(same.skip, []);
    assert.ok(same.restore.includes("Wi-Fi") && same.restore.includes("Bluetooth devices") && same.restore.includes("Logitech account files"));
  });

  it("names the account files as skipped when the bundle omitted them (sign-in off)", () => {
    const omitted = JSON.stringify({
      format: "harmony-owner-bundle-v3", formatVersion: 3, source: { hubId: "1" },
      accountFiles: "omitted-signin-off",
      files: { "DeviceList.json": "{}" },
    });
    const plan = describeRestore(omitted, "1");
    assert.equal(plan.hasAccountFiles, false);
    assert.equal(plan.accountFilesOmitted, true);
    assert.ok(plan.skip.includes("Logitech account files (not in this backup)"), plan.skip.join("; "));
    const plain = describeRestore(v3("1"), "1");
    assert.equal(plain.accountFilesOmitted, false);
    assert.ok(!plain.skip.some((t) => /not in this backup/.test(t)));
  });

  it("restores only the three lists for devices only", () => {
    const plan = describeRestore(v3("1"), "1", { devicesOnly: true });
    assert.deepEqual(plan.restore, ["Devices, functions and protocols"]);
  });

  const SAME_HUB_ONLY = {
    "bthid_target": "type=btkeyboard\nbdaddr=AA:BB:CC:DD:EE:01\n",
    "bthid_profile": "type=btkeyboard\n",
    "usb_eth.conf": "ENABLED=1\nIP_MODE=dhcp\n",
    "androidtv/tvs.tsv": "androidtv1a2b3c4d\t192.0.2.50\n",
    "androidtv/client.key.der": "MIIBAAIBAPr7AP9GQUtFS0VZ",
    "webos/tvs.tsv": "webos1a2b3c4d\t192.0.2.51\n",
  };

  it("brings the same-hub-only settings back on the same hub, and only there", () => {
    const same = describeRestore(v3("1", SAME_HUB_ONLY), "1");
    for (const label of ["Bluetooth keyboard target", "Wired Ethernet settings", "Android TV pairings", "webOS TV pairings"]) {
      assert.ok(same.restore.includes(label), label);
    }
    assert.deepEqual(same.skip, []);

    const other = describeRestore(v3("2", SAME_HUB_ONLY), "1");
    for (const label of ["Bluetooth keyboard target", "Wired Ethernet settings", "Android TV pairings", "webOS TV pairings"]) {
      assert.ok(other.skip.includes(`${label} belongs to the other hub`), label);
      assert.ok(!other.restore.includes(label), label);
    }

    /* No source hub to compare: skipped too, when a bundle carries them. */
    const unknown = describeRestore(
      JSON.stringify({ format: "harmony-owner-bundle-v3", formatVersion: 3, files: { "DeviceList.json": "{}", ...SAME_HUB_ONLY } }),
      "1",
    );
    assert.equal(unknown.relation, "unknown");
    assert.ok(unknown.skip.includes("Android TV pairings (only restored on the hub it was taken from)"));
    assert.ok(!unknown.restore.includes("Bluetooth keyboard target"));
  });

  it("names files the export left out (exportSkipped) as skipped", () => {
    const bundle = JSON.stringify({
      format: "harmony-owner-bundle-v3", formatVersion: 3, source: { hubId: "1" },
      exportSkipped: ["androidtv/tvs.tsv", "resources/CD_1.json"],
      files: { "DeviceList.json": "{}" },
    });
    const plan = describeRestore(bundle, "1");
    assert.ok(plan.skip.includes("androidtv/tvs.tsv (left out of the backup when it was taken)"), plan.skip.join("; "));
    assert.ok(plan.skip.includes("resources/CD_1.json (left out of the backup when it was taken)"));
  });
});
