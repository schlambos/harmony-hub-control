// The simulator's Enigma2 flow, through the real server: connection test
// (connecting → checking → paired) then the /api/enigma2/devices writer.
import { describe, it, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 19100 + Math.floor(Math.random() * 200);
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

describe("simulator Enigma2 connection test + writer", () => {
  it("walks connecting → checking → paired with an enigma2 id, for a hostname", async () => {
    const started = await post("/api/enigma2/pair-start", {
      host: "dreambox.lan", port: 80, https: false, username: "", password: "", name: "Living room",
    });
    assert.equal(started.ok, true, JSON.stringify(started));
    let reply = null;
    const deadline = Date.now() + 10000;
    while (Date.now() < deadline) {
      reply = await (await fetch(`${BASE}/api/enigma2/pair-status`)).json();
      if (reply.state === "paired") break;
      await new Promise((r) => setTimeout(r, 200));
    }
    assert.equal(reply.state, "paired", JSON.stringify(reply));
    assert.match(reply.boxId, /^enigma2[0-9a-f]{8}$/);

    const status = await (await fetch(`${BASE}/api/enigma2/status`)).json();
    assert.equal(status.boxes.length, 1);
    assert.equal(status.boxes[0].id, reply.boxId);
    assert.equal(status.boxes[0].host, "dreambox.lan");
    assert.equal(status.boxes[0].power, "on");
    assert.equal("password" in status.boxes[0], false);

    const found = await (await fetch(`${BASE}/api/enigma2/discover`)).json();
    assert.equal(found.found[0].paired, reply.boxId);
  });

  it("refuses a bad address at pair-start", async () => {
    const reply = await post("/api/enigma2/pair-start", { host: "not a host!", port: 80, https: false });
    assert.equal(reply.ok, false, JSON.stringify(reply));
  });

  it("gives the device the full Enigma2 command set, with no inputs", async () => {
    const reply = await post("/api/enigma2/devices", { devices: [
      { entity: "enigma211111111", name: "Living room" },
    ] });
    assert.equal(reply.ok, true, JSON.stringify(reply));

    const config = await (await fetch(`${BASE}/api/activity-config`)).json();
    const boxes = config.deviceList.DevicesWithFeatures.filter((e) =>
      String(e.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-enigma2-"));
    assert.equal(boxes.length, 1);
    assert.equal(boxes[0].Device.Manufacturer, "Enigma2");
    const names = boxes[0].Commands.map((c) => c.Name);
    for (const want of ["PowerOn", "PowerOff", "PowerToggle", "DirectionUp", "Select", "Back",
                        "Home", "Menu", "Exit", "VolumeUp", "Mute", "ChannelUp", "ChannelDown",
                        "Red", "Blue", "Play", "Pause", "Stop", "Record", "FastForward", "Rewind",
                        "Info", "Guide", "Number0", "Number9", "Enter"]) {
      assert.ok(names.includes(want), `missing ${want}`);
    }
    assert.equal(boxes[0].Commands.length, 64);
  });

  it("refuses a device whose entity is not an Enigma2 receiver id", async () => {
    const reply = await post("/api/enigma2/devices", { devices: [
      { entity: "firetv11111111", name: "Wrong Kind" },
    ] });
    assert.equal(reply.ok, false, JSON.stringify(reply));
  });
});
