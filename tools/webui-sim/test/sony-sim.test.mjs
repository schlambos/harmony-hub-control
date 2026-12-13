// The simulator's Sony Bravia flow, through the real server: pair with the
// pre-shared key, then the /api/sony/devices writer and its command set.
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

describe("simulator Sony Bravia pairing + writer", () => {
  let tvId = "";

  it("refuses pairing without a pre-shared key", async () => {
    const started = await post("/api/sony/pair-start", { host: "192.168.1.40", psk: "" });
    assert.equal(started.ok, false, JSON.stringify(started));
    assert.match(started.error, /pre-shared key/);
  });

  it("walks connecting → paired with a sony id", async () => {
    const started = await post("/api/sony/pair-start", { host: "192.168.1.40", name: "Den TV", psk: "key1" });
    assert.equal(started.ok, true, JSON.stringify(started));
    let reply = null;
    const deadline = Date.now() + 10000;
    while (Date.now() < deadline) {
      reply = await (await fetch(`${BASE}/api/sony/pair-status`)).json();
      if (reply.state === "paired") break;
      await new Promise((r) => setTimeout(r, 200));
    }
    assert.equal(reply.state, "paired", JSON.stringify(reply));
    assert.match(reply.tvId, /^sony[0-9a-f]{8}$/);
    tvId = reply.tvId;

    const status = await (await fetch(`${BASE}/api/sony/status`)).json();
    assert.equal(status.tvs.length, 1);
    assert.equal(status.tvs[0].id, tvId);
    assert.equal(status.tvs[0].power, "on");
    assert.equal(status.tvs[0].vendor, "Sony");
    assert.equal(status.tvs[0].inputs.length, 5);
    assert.equal(JSON.stringify(status).includes("key1"), false, "the key must not ride in a status reply");
  });

  it("refresh returns the learned inputs", async () => {
    const res = await post("/api/sony/refresh", { id: tvId });
    assert.equal(res.ok, true, JSON.stringify(res));
    assert.equal(res.sony.inputs.length, 5);
    assert.equal(res.sony.inputs[0].slot, "tuner");
  });

  it("gives the device the full Sony command set", async () => {
    const reply = await post("/api/sony/devices", { devices: [
      { entity: "sony11111111", name: "Den TV" },
    ] });
    assert.equal(reply.ok, true, JSON.stringify(reply));

    const config = await (await fetch(`${BASE}/api/activity-config`)).json();
    const tvs = config.deviceList.DevicesWithFeatures.filter((e) =>
      String(e.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-sony-"));
    assert.equal(tvs.length, 1);
    assert.equal(tvs[0].Device.Manufacturer, "Sony");
    const names = tvs[0].Commands.map((c) => c.Name);
    for (const want of ["PowerOn", "PowerOff", "DirectionUp", "Select", "VolumeUp", "Mute",
                        "Number5", "ChannelUp", "Play", "Record", "InputHdmi1", "InputHdmi4", "InputTuner"]) {
      assert.ok(names.includes(want), `missing ${want}`);
    }
    assert.equal(tvs[0].Commands.length, 63);
    const inputs = tvs[0].DeviceFeatures[0].Inputs.map((i) => i.InputName);
    assert.deepEqual(inputs, ["TV (tuner)", "HDMI 1", "HDMI 2", "HDMI 3", "HDMI 4"]);
  });

  it("refuses a device whose entity is not a paired Sony id", async () => {
    const reply = await post("/api/sony/devices", { devices: [
      { entity: "firetv11111111", name: "Wrong Kind" },
    ] });
    assert.equal(reply.ok, false, JSON.stringify(reply));
  });
});
