// The simulator's Fire TV flow, through the real server: pair (prompt
// accepted by the sim) then the /api/firetv/devices writer.
import { describe, it, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 18900 + Math.floor(Math.random() * 200);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;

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

describe("simulator Fire TV pairing + writer", () => {
  it("walks preparing → connecting → checking → paired with a firetv id", async () => {
    const started = await post("/api/firetv/pair-start", { host: "192.168.1.40", name: "Den Fire TV" });
    assert.equal(started.ok, true, JSON.stringify(started));
    let reply = null;
    const deadline = Date.now() + 10000;
    while (Date.now() < deadline) {
      reply = await (await fetch(`${BASE}/api/firetv/pair-status`)).json();
      if (reply.state === "paired") break;
      await new Promise((r) => setTimeout(r, 200));
    }
    assert.equal(reply.state, "paired", JSON.stringify(reply));
    assert.match(reply.tvId, /^firetv[0-9a-f]{8}$/);

    const status = await (await fetch(`${BASE}/api/firetv/status`)).json();
    assert.equal(status.tvs.length, 1);
    assert.equal(status.tvs[0].id, reply.tvId);
    assert.equal(status.tvs[0].power, "on");
  });

  it("gives the device the full Fire TV command set", async () => {
    const reply = await post("/api/firetv/devices", { devices: [
      { entity: "firetv11111111", name: "Den Fire TV" },
    ] });
    assert.equal(reply.ok, true, JSON.stringify(reply));

    const config = await (await fetch(`${BASE}/api/activity-config`)).json();
    const tvs = config.deviceList.DevicesWithFeatures.filter((e) =>
      String(e.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-firetv-"));
    assert.equal(tvs.length, 1);
    assert.equal(tvs[0].Device.Manufacturer, "Amazon");
    const names = tvs[0].Commands.map((c) => c.Name);
    for (const want of ["PowerOn", "PowerOff", "DirectionUp", "Select", "VolumeUp", "Mute",
                        "PlayPause", "SkipForward", "Search", "InputHdmi1", "InputHdmi4"]) {
      assert.ok(names.includes(want), `missing ${want}`);
    }
    assert.equal(tvs[0].Commands.length, 30);
  });

  it("refuses a device whose entity is not a paired Fire TV id", async () => {
    const reply = await post("/api/firetv/devices", { devices: [
      { entity: "androidtv11111111", name: "Wrong Kind" },
    ] });
    assert.equal(reply.ok, false, JSON.stringify(reply));
  });
});
