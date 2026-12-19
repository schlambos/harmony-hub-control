// Generic plugin install, radio and pairing routes through the real sim server.
import { describe, it, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const manifest = readFileSync(new URL("../../../payload/plugins/com.melodious.wii/manifest.json", import.meta.url));
const header = Buffer.alloc(8);
header.write("MPK1", 0, "ascii");
header.writeUInt32BE(manifest.length, 4);
const MPK = Buffer.concat([header, manifest, Buffer.from("simulator worker")]);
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

const post = async (path, body) => {
  const response = await fetch(`${BASE}${path}`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
  return response.json();
};

const pair = (action, params = {}) => post("/api/plugins/v1/pair", {
  id: "com.melodious.wii", action, params,
});

describe("simulator generic Wii plugin", () => {
  it("lists the radio capability without marking other plugins as radio users", async () => {
    const installed = await (await fetch(`${BASE}/api/plugins/v1`)).json();
    const wii = installed.plugins.find((item) => item.manifest.id === "com.melodious.wii");
    const xbox = installed.plugins.find((item) => item.manifest.id === "com.melodious.xbox");
    assert.ok(wii.manifest.capabilities.includes("radio"));
    assert.equal(xbox.manifest.capabilities.includes("radio"), false);
    const health = await (await fetch(`${BASE}/api/plugins/v1/health`)).json();
    assert.equal(health.workers.find((worker) => worker.id === "com.melodious.wii").radio, true);
    assert.equal(health.workers.find((worker) => worker.id === "com.melodious.xbox").radio, false);
  });

  it("inspects MPK framing without confusing it for form data", async () => {
    const bytes = MPK;
    const response = await fetch(`${BASE}/api/plugins/v1/inspect`, {
      method: "POST", headers: { "Content-Type": "application/octet-stream" }, body: bytes,
    });
    const reply = await response.json();
    assert.equal(reply.ok, true, JSON.stringify(reply));
    assert.equal(reply.manifest.id, "com.melodious.wii");
    assert.equal(reply.size, bytes.length);
    assert.ok(bytes.length <= 256 * 1024);
  });

  it("walks Find console through success and saves the returned MAC", async () => {
    const started = await pair("start", { deviceId: "wii-sim1", typeId: "wii", name: "Living Room", values: {} });
    assert.equal(started.ok, true, JSON.stringify(started));
    const sessionId = started.result.sessionId;
    let status = started.result;
    const deadline = Date.now() + 5000;
    while (!["success", "error"].includes(status.state) && Date.now() < deadline) {
      await new Promise((resolve) => setTimeout(resolve, 200));
      status = (await pair("status", { sessionId })).result;
    }
    assert.equal(status.state, "success", JSON.stringify(status));
    assert.equal(status.settings.values.mac, "AA:BB:CC:11:22:33");
    const saved = await post("/api/plugins/v1/devices", {
      pluginId: "com.melodious.wii", deviceId: "wii-sim1", typeId: "wii",
      name: "Living Room", values: status.settings.values,
    });
    assert.equal(saved.ok, true, JSON.stringify(saved));
    const list = await (await fetch(`${BASE}/api/plugins/v1/devices?pluginId=com.melodious.wii`)).json();
    assert.equal(list.devices[0].values.mac, "AA:BB:CC:11:22:33");
  });

  it("returns plain no-adapter and busy errors", async () => {
    const missing = await pair("start", { deviceId: "wii-sim1", values: { mac: "00:00:00:00:00:01" } });
    assert.equal(missing.ok, false);
    assert.equal(missing.error.code, "unavailable");
    assert.match(missing.error.message, /No Bluetooth adapter/);
    const busy = await pair("start", { deviceId: "wii-sim1", values: { mac: "00:00:00:00:00:02" } });
    assert.equal(busy.error.code, "busy");
    assert.match(busy.error.message, /radio is busy/);
  });

  it("keeps the same-origin JSON check on pairing", async () => {
    const response = await fetch(`${BASE}/api/plugins/v1/pair`, {
      method: "POST", headers: { "Content-Type": "text/plain" }, body: "{}",
    });
    assert.equal(response.status, 403);
  });
});
