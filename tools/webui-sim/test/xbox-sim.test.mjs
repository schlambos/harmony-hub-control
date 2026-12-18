// The simulator's /api/xbox/devices writer and pairing walk, through the real server.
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

const post = async (path, body) => (await fetch(`${BASE}${path}`, {
  method: "POST",
  headers: { "Content-Type": "application/json" },
  body: JSON.stringify(body),
})).json();

describe("simulator Xbox pairing and writer", () => {
  it("walks connecting to paired with an xbox id", async () => {
    const started = await post("/api/xbox/pair-start", { host: "192.168.1.40", name: "Cinema Xbox" });
    assert.equal(started.state, "connecting", JSON.stringify(started));
    const deadline = Date.now() + 5000;
    let status = started;
    while (status.state !== "paired" && Date.now() < deadline) {
      await new Promise((r) => setTimeout(r, 300));
      status = await (await fetch(`${BASE}/api/xbox/pair-status`)).json();
    }
    assert.equal(status.state, "paired", JSON.stringify(status));
    assert.match(status.consoleId, /^xbox[0-9a-f]+$/);

    const list = await (await fetch(`${BASE}/api/xbox/status`)).json();
    assert.equal(list.consoles.length, 1);
    assert.equal(list.consoles[0].id, status.consoleId);
  });

  it("refuses a bad address at pairing", async () => {
    const started = await post("/api/xbox/pair-start", { host: "nope", name: "" });
    assert.equal(started.ok, false);
  });

  it("writes the Xbox device with PowerOn only, GameConsole type", async () => {
    const status = await (await fetch(`${BASE}/api/xbox/status`)).json();
    const entity = status.consoles[0].id;
    const reply = await post("/api/xbox/devices", { devices: [{ entity, name: "Cinema Xbox" }] });
    assert.equal(reply.ok, true, JSON.stringify(reply));
    assert.deepEqual(reply.added, ["Cinema Xbox"]);

    const config = await (await fetch(`${BASE}/api/activity-config`)).json();
    const entry = config.deviceList.DevicesWithFeatures.find((e) =>
      String(e.Device?.AutoDetectedDevice?.Id ?? "").startsWith("melodious-xbox-"));
    assert.ok(entry, "hub device written");
    assert.equal(entry.Device.Manufacturer, "Microsoft");
    assert.equal(entry.Device.DeviceType, 23);
    assert.deepEqual(entry.Commands.map((c) => c.Name), ["PowerOn"]);
    assert.equal(entry.Device.Tokens.Parameters[0].Value, entity);

    // Re-saving the same set updates rather than duplicating.
    const again = await post("/api/xbox/devices", { devices: [{ entity, name: "Movie Xbox" }] });
    assert.deepEqual(again.updated, ["Movie Xbox"]);
    const removed = await post("/api/xbox/devices", { devices: [] });
    assert.deepEqual(removed.removed, ["Movie Xbox"]);
  });

  it("refuses an unpaired entity", async () => {
    const reply = await post("/api/xbox/devices", { devices: [{ entity: "bogus", name: "Nope" }] });
    assert.equal(reply.ok, false);
  });
});
