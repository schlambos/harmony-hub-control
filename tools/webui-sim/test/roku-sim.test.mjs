// The simulator's /api/roku/devices writer and Roku endpoints, through the real server.
import { describe, it, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 18700 + Math.floor(Math.random() * 200);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;

const post = (path, body) => fetch(`${BASE}${path}`, {
  method: "POST",
  headers: { "Content-Type": "application/json" },
  body: JSON.stringify(body),
}).then((r) => r.json());

before(async () => {
  proc = spawn(process.execPath, [SERVER], { env: { ...process.env, PORT: String(PORT) }, stdio: ["ignore", "pipe", "pipe"] });
  await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error("simulator didn't start")), 10000);
    proc.stdout.on("data", (chunk) => {
      if (String(chunk).includes("Listening")) {
        clearTimeout(timer);
        resolve();
      }
    });
    proc.on("exit", (code) => reject(new Error(`simulator exited (${code})`)));
  });
});

after(() => proc?.kill());

describe("simulator Roku endpoints", () => {
  it("checks an address, learns its apps, and remembers the device", async () => {
    const started = await post("/api/roku/pair-start", { host: "192.168.1.40", name: "Den Roku" });
    assert.equal(started.ok, true, JSON.stringify(started));
    const ps = await (await fetch(`${BASE}/api/roku/pair-status`)).json();
    assert.equal(ps.state, "paired", JSON.stringify(ps));
    assert.match(ps.tvId || "", /^roku[0-9a-f]{8}$/);

    const status = await (await fetch(`${BASE}/api/roku/status`)).json();
    assert.equal(status.roks.length, 1);
    assert.deepEqual(status.roks[0].apps.map((a) => a.id), ["12", "8378", "99988"]);

    const again = await post("/api/roku/pair-start", { host: "192.168.1.40", name: "Den Roku" });
    const ps2 = await (await fetch(`${BASE}/api/roku/pair-status`)).json();
    assert.equal(ps2.tvId, ps.tvId, "re-checking the same address reuses the device");
  });

  it("fails plainly for a silent address", async () => {
    await post("/api/roku/pair-start", { host: "192.168.1.99", name: "Ghost" });
    const ps = await (await fetch(`${BASE}/api/roku/pair-status`)).json();
    assert.equal(ps.state, "failed");
    assert.match(ps.error || "", /isn't answering/);
  });

  it("discovers Rokus and marks the paired one", async () => {
    const st = await (await fetch(`${BASE}/api/roku/discover`)).json();
    assert.equal(st.ok, true);
    const rows = st.found;
    assert.equal(rows.length, 2);
    const paired = rows.find((r) => r.paired);
    assert.equal(paired?.host, "192.168.1.40");
  });

  it("commits a Roku device with fixed commands, inputs and app commands", async () => {
    const status = await (await fetch(`${BASE}/api/roku/status`)).json();
    const entity = status.roks[0].id;
    const reply = await post("/api/roku/devices", {
      devices: [{
        entity,
        name: "Den Roku",
        host: "192.168.1.40",
        apps: [{ name: "App Netflix", id: "12" }],
      }],
    });
    assert.equal(reply.ok, true, JSON.stringify(reply));

    const config = await (await fetch(`${BASE}/api/activity-config`)).json();
    const entries = config.deviceList.DevicesWithFeatures.filter((e) =>
      String(e.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-roku-"));
    assert.equal(entries.length, 1);
    const entry = entries[0];
    const names = entry.Commands.map((c) => c.Name);
    assert.ok(names.includes("PowerOn") && names.includes("Home") && names.includes("Input HDMI 1"));
    const app = entry.Commands.find((c) => c.Name === "App Netflix");
    assert.equal(app.Parameters.find((p) => p.Key === "{c}")?.Value, "app:12");
    const power = entry.DeviceFeatures.find((f) => f.__type === "PowerFeature");
    assert.equal(power.PowerTypeId, 1);
    assert.equal(power.PowerOnActions[0].IRCommandName, "PowerOn");
    const inputs = entry.DeviceFeatures.find((f) => f.__type === "InputFeature");
    assert.deepEqual(inputs.Inputs.map((i) => i.InputName), ["Tuner", "HDMI 1", "HDMI 2", "HDMI 3", "HDMI 4", "AV 1"]);
    assert.deepEqual(entry.Device.Tokens.Parameters, [{ Key: "{d}", Value: entity }]);
  });

  it("refuses a bad Roku id and an app without an id", async () => {
    const bad = await post("/api/roku/devices", { devices: [{ entity: "webos1234abcd", name: "Wrong" }] });
    assert.equal(bad.ok, false);
    const noId = await post("/api/roku/devices", {
      devices: [{ entity: "roku1234abcd", name: "Den Roku 2", apps: [{ name: "App Netflix" }] }],
    });
    assert.equal(noId.ok, false, JSON.stringify(noId));
  });
});
