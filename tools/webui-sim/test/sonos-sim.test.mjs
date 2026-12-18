// The simulator's /api/sonos/devices writer and Sonos endpoints, through the real server.
import { describe, it, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import { readDeviceSettings } from "../public/js/views/device-settings-model.js";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 18700 + Math.floor(Math.random() * 200);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;

const post = (path, body) => fetch(`${BASE}${path}`, {
  method: "POST",
  headers: { "Content-Type": "application/json" },
  body: JSON.stringify(body),
}).then((r) => r.json());

const get = (path) => fetch(`${BASE}${path}`).then((r) => r.json());

async function pairSettled() {
  for (let i = 0; i < 40; i += 1) {
    const ps = await get("/api/sonos/pair-status");
    if (ps.state === "paired" || ps.state === "failed") return ps;
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
  throw new Error("pairing never settled");
}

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

describe("simulator Sonos endpoints", () => {
  it("checks an address, learns its Favourites, and remembers the speaker", async () => {
    const started = await post("/api/sonos/pair-start", { host: "192.168.1.40", name: "Kitchen Sonos" });
    assert.equal(started.ok, true, JSON.stringify(started));
    const ps = await pairSettled();
    assert.equal(ps.state, "paired", JSON.stringify(ps));
    assert.match(ps.tvId || "", /^sonos[0-9a-f]{8}$/);

    const status = await get("/api/sonos/status");
    assert.equal(status.sonos.length, 1);
    assert.deepEqual(status.sonos[0].favourites.map((f) => f.id), ["1", "2"]);
    assert.equal(status.sonos[0].model, "Sonos Era 100");

    await post("/api/sonos/pair-start", { host: "192.168.1.40", name: "Kitchen Sonos" });
    const ps2 = await pairSettled();
    assert.equal(ps2.tvId, ps.tvId, "re-checking the same address reuses the speaker");
  });

  it("refresh returns the speaker with its Favourites", async () => {
    const status = await get("/api/sonos/status");
    const res = await post("/api/sonos/refresh", { id: status.sonos[0].id });
    assert.equal(res.ok, true, JSON.stringify(res));
    assert.equal(res.sonos.favourites.length, 2);
  });

  it("discovers speakers and marks the paired one", async () => {
    const st = await get("/api/sonos/discover");
    assert.equal(st.ok, true);
    const rows = st.found;
    assert.equal(rows.length, 1);
    assert.equal(rows[0].paired?.startsWith("sonos"), true);
    assert.equal(rows[0].host, "192.168.1.40");
  });

  it("commits a Sonos device with fixed commands, inputs and Favourite commands", async () => {
    const status = await get("/api/sonos/status");
    const entity = status.sonos[0].id;
    const reply = await post("/api/sonos/devices", {
      devices: [{
        entity,
        name: "Kitchen Sonos",
        host: "192.168.1.40",
        favourites: [
          { name: "Favourite BBC Radio 2", id: "1" },
          { name: "Favourite Morning Playlist", id: "2" },
        ],
      }],
    });
    assert.equal(reply.ok, true, JSON.stringify(reply));

    const config = await get("/api/activity-config");
    const entries = config.deviceList.DevicesWithFeatures.filter((e) =>
      String(e.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-sonos-"));
    assert.equal(entries.length, 1);
    const entry = entries[0];
    const names = entry.Commands.map((c) => c.Name);
    assert.ok(names.includes("Play") && names.includes("Pause") && names.includes("VolumeUp") && names.includes("InputLineIn"));
    const fav = entry.Commands.find((c) => c.Name === "Favourite BBC Radio 2");
    assert.equal(fav.Parameters.find((p) => p.Key === "{c}")?.Value, "fav:1");
    const inputs = entry.DeviceFeatures.find((f) => f.__type === "InputFeature");
    assert.deepEqual(inputs.Inputs.map((i) => i.InputName), ["Line-In", "TV"]);
    const power = entry.DeviceFeatures.find((f) => f.__type === "PowerFeature");
    assert.equal(power?.PowerTypeId, 0, "Sonos has no activity power commands");
    assert.deepEqual(power?.PowerOnActions, []);
    assert.deepEqual(power?.PowerOffActions, []);
    assert.deepEqual(power?.PowerToggleActions, []);
    const settings = readDeviceSettings(entry);
    assert.equal(settings.hasPowerFeature, true);
    assert.equal(settings.power.type, "none");
    assert.deepEqual(entry.Device.Tokens.Parameters, [{ Key: "{d}", Value: entity }]);
  });

  it("refuses a bad speaker id", async () => {
    const bad = await post("/api/sonos/devices", { devices: [{ entity: "roku1234abcd", name: "Wrong" }] });
    assert.equal(bad.ok, false);
  });
});
