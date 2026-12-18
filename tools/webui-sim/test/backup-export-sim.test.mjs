// The simulator's owner bundle (GET /export/bundle) has the shape the hub's
// restores from (routes_backup.c: every member a string under "files"), so
// a round trip in the simulator shows what a round trip on a hub would:
// the same members, the same "what came back" lists.
import { describe, it, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { describeRestore, validateImportPayload } from "../public/js/views/backup-model.js";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../../..");
const SERVER = path.join(ROOT, "tools/webui-sim/server.mjs");
// A range of its own (the other simulator tests use 18700-19299).
const PORT = 19300 + Math.floor(Math.random() * 90);
const BASE = `http://127.0.0.1:${PORT}`;
// As routes_backup.c's bundle_restore checks them: presence, then each
// member's own shape (validate_import_payload per target).
const REQUIRED = {
  "DeviceList.json": "devices", "FunctionList.json": "functions", "ProtocolList.json": "protocols",
  "mqtt-config.json": "mqtt", "wpa_supplicant.conf": "wifi",
  "ActivityList.json": "activities", "MapList.json": "maps", "AutomationConfig.json": "automation",
  "bt-devices.json": "bluetooth", "activity-restrictions.json": "restrictions",
};
const SAME_AS_SINGLE_EXPORT = {
  "DeviceList.json": "/export/devices", "ActivityList.json": "/export/activities",
  "MapList.json": "/export/maps", "FunctionList.json": "/export/functions",
  "ProtocolList.json": "/export/protocols", "activity-restrictions.json": "/export/restrictions",
};

describe("simulator /export/bundle", () => {
  let proc;
  before(async () => {
    proc = spawn(process.execPath, [SERVER], { env: { ...process.env, PORT: String(PORT) }, stdio: ["ignore", "pipe", "pipe"] });
    await new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error("simulator didn't start")), 15000);
      proc.stdout.on("data", (chunk) => {
        if (String(chunk).includes("Listening")) { clearTimeout(timer); resolve(); }
      });
      proc.on("exit", (code) => reject(new Error(`simulator exited (${code})`)));
    });
  });
  after(() => proc?.kill());

  it("is a v3 owner bundle: a format, a source hub and string members under files", async () => {
    const res = await fetch(`${BASE}/export/bundle`);
    assert.equal(res.status, 200);
    assert.match(res.headers.get("content-disposition") || "", /filename="harmony-owner-bundle\.json"/);
    const bundle = await res.json();
    assert.equal(bundle.format, "harmony-owner-bundle-v3");
    assert.equal(bundle.formatVersion, 3);
    assert.equal(typeof bundle.source?.hubId, "string");
    assert.equal(bundle.accountFiles, "omitted-signin-off", "the simulator's sign-in is off, as the hub's default is");
    assert.equal(bundle.simulated, true);
    assert.ok(bundle.files && typeof bundle.files === "object", "the members are under \"files\"");
    for (const [name, text] of Object.entries(bundle.files)) {
      assert.equal(typeof text, "string", `${name} is a string member`);
      assert.ok(text.length > 0, `${name} is not empty (an empty member reads as "restore nothing")`);
    }
  });

  it("carries every member the hub's restore requires, each in the shape it checks", async () => {
    const { files } = await (await fetch(`${BASE}/export/bundle`)).json();
    for (const [name, target] of Object.entries(REQUIRED)) {
      assert.ok(files[name], `the bundle has ${name}`);
      const shape = validateImportPayload(target, files[name]);
      assert.equal(shape.ok, true, `${name}: ${shape.message}`);
    }
    assert.equal(files["cloud-blocker.conf"], "1\n", "the cloud blocker is on, as on a hub");
  });

  it("holds what the single exports hold", async () => {
    const { files } = await (await fetch(`${BASE}/export/bundle`)).json();
    for (const [name, route] of Object.entries(SAME_AS_SINGLE_EXPORT)) {
      const single = await (await fetch(`${BASE}${route}`)).json();
      assert.deepEqual(JSON.parse(files[name]), single, `${name} equals ${route}`);
    }
  });

  it("restores into the simulator with the lists a hub's bundle gives", async () => {
    const text = await (await fetch(`${BASE}/export/bundle`)).text();
    const bundle = JSON.parse(text);
    const plan = describeRestore(text, "20263244", {});
    assert.ok(plan, "the web app's summary can read the bundle");
    assert.equal(plan.relation, "same-hub");
    const res = await fetch(`${BASE}/api/import?target=bundle`, {
      method: "POST", headers: { "Content-Type": "application/json" }, body: text,
    });
    const reply = await res.json();
    assert.equal(res.status, 200, reply.error);
    assert.equal(reply.ok, true);
    assert.deepEqual([reply.source, reply.restored, reply.skipped], [plan.relation, plan.restore, plan.skip]);
    assert.deepEqual(reply.restored, [
      "Devices, functions, protocols, activities, button maps, automation, MQTT",
      "Wi-Fi",
      "Bluetooth devices",
      "Time zone, two-screen and multi-remote settings",
      "Bluetooth keyboard target",
      "Wired Ethernet settings",
      "Android TV pairings",
      "webOS TV pairings",
    ]);
    /* The simulator's stand-ins for the same-hub-only settings, clearly fake
       and never empty; web sign-in / SSH settings are never in a bundle. */
    for (const name of ["bthid_target", "bthid_profile", "usb_eth.conf", "androidtv/tvs.tsv", "androidtv/client.key.der", "webos/tvs.tsv"]) {
      assert.ok(bundle.files[name]?.length > 0, `${name} is a non-empty stand-in`);
    }
    assert.ok(!("webui_auth.conf" in bundle.files) && !("ssh_key_only.conf" in bundle.files));
    assert.deepEqual(reply.skipped, ["Logitech account files (not in this backup)"]);
  });
});
