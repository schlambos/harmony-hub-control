// The simulator's Denon flow, through the real server: pair a receiver
// (renamed inputs) and a HEOS player (favourites), then the writers.
import { describe, it, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 19100 + Math.floor(Math.random() * 200);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;
let avrId;
let heosId;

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

async function post(path, body) {
  const res = await fetch(`${BASE}${path}`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
  return res.json();
}

async function pairAndWait(params, timeout = 10000) {
  const started = await post("/api/denon/pair-start", params);
  assert.equal(started.ok, true, JSON.stringify(started));
  const deadline = Date.now() + timeout;
  let reply = null;
  while (Date.now() < deadline) {
    reply = await (await fetch(`${BASE}/api/denon/pair-status`)).json();
    if (reply.state === "paired" || reply.state === "failed") break;
    await new Promise((r) => setTimeout(r, 150));
  }
  return reply;
}

describe("simulator Denon pairing + writers", () => {
  it("pairs a receiver with renamed inputs and writes its full command set", async () => {
    const reply = await pairAndWait({ typeId: "avr", host: "192.168.1.50", name: "Cinema" });
    assert.equal(reply.state, "paired", JSON.stringify(reply));
    assert.match(reply.deviceId, /^denonavr[0-9a-f]{8}$/);
    avrId = reply.deviceId;
    const inputs = Object.fromEntries(reply.inputs.map((i) => [i.code, i.name]));
    assert.equal(inputs.HDMI1, "Apple TV");

    const status = await (await fetch(`${BASE}/api/denon/status`)).json();
    assert.ok(status.devices.some((d) => d.id === avrId && d.typeId === "avr"));

    const saved = await post("/api/denon/devices", { devices: [{
      entity: avrId, name: "Cinema", manufacturer: "Denon", model: "AVR-X3800H",
      inputs: reply.inputs,
    }] });
    assert.equal(saved.ok, true, JSON.stringify(saved));

    const config = await (await fetch(`${BASE}/api/activity-config`)).json();
    const tvs = config.deviceList.DevicesWithFeatures.filter((e) =>
      String(e.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-denonavr-"));
    assert.equal(tvs.length, 1);
    const names = tvs[0].Commands.map((c) => c.Name);
    for (const want of ["PowerOn", "PowerOff", "VolumeUp", "Mute", "Input Apple TV",
                        "Input HDMI 2", "SoundModeStereo", "Zone2PowerOn", "Zone3Mute"]) {
      assert.ok(names.includes(want), `missing ${want}`);
    }
    const renamed = tvs[0].Commands.find((c) => c.Name === "Input Apple TV");
    assert.equal(renamed.Parameters.find((p) => p.Key === "{c}").Value, "inputhdmi1");
  });

  it("pairs a HEOS player with favourites and writes favourite commands", async () => {
    const reply = await pairAndWait({ typeId: "heos", host: "192.168.1.51", name: "Living Room" });
    assert.equal(reply.state, "paired", JSON.stringify(reply));
    assert.match(reply.deviceId, /^heos[0-9a-f]{8}$/);
    heosId = reply.deviceId;
    assert.equal(reply.favourites.length, 2);

    const saved = await post("/api/denon/heos-devices", { devices: [{
      entity: heosId, name: "Living Room", manufacturer: "HEOS", model: "HEOS 7",
      favourites: reply.favourites.map((f) => ({ name: `Favourite ${f.name}`, mid: f.mid })),
    }] });
    assert.equal(saved.ok, true, JSON.stringify(saved));

    const config = await (await fetch(`${BASE}/api/activity-config`)).json();
    const players = config.deviceList.DevicesWithFeatures.filter((e) =>
      String(e.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-heos-"));
    assert.equal(players.length, 1);
    const names = players[0].Commands.map((c) => c.Name);
    for (const want of ["Play", "Pause", "Stop", "Next", "VolumeUp", "Mute", "Preset1", "Preset6",
                        "Favourite Radio Paradise", "Favourite Jazz FM"]) {
      assert.ok(names.includes(want), `missing ${want}`);
    }
    const fav = players[0].Commands.find((c) => c.Name === "Favourite Jazz FM");
    assert.equal(fav.Parameters.find((p) => p.Key === "{c}").Value, "fav:mid-jazz-fm");
    // The receiver committed earlier is untouched by the HEOS commit.
    assert.ok(config.deviceList.DevicesWithFeatures.some((e) =>
      String(e.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-denonavr-")));
  });

  it("refuses a device whose entity is not that kind's id", async () => {
    const reply = await post("/api/denon/devices", { devices: [
      { entity: "heos11111111", name: "Wrong Kind" },
    ] });
    assert.equal(reply.ok, false, JSON.stringify(reply));
  });

  it("discovery lists both kinds", async () => {
    const reply = await (await fetch(`${BASE}/api/denon/discover`)).json();
    const kinds = new Set(reply.found.map((f) => f.typeId));
    assert.ok(kinds.has("avr") && kinds.has("heos"), JSON.stringify(reply.found));
  });
});
