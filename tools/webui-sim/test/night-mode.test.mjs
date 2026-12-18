// Night mode for the hub light (#279): the Settings switch's model, and the simulator's
// /api/night-mode and /api/version. 3.0 is Linux 6.18 only, so the model no longer
// gates the switch on the hub's supported flag (the sim can still report it).
import { describe, it, before, after, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import { nightModeDisabled, nightModeStatus } from "../public/js/views/night-mode-model.js";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 19090 + Math.floor(Math.random() * 90);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;

const post = (path, body) => fetch(`${BASE}${path}`, {
  method: "POST",
  headers: { "Content-Type": "application/json" },
  body: JSON.stringify(body),
});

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
beforeEach(() => post("/api/sim/reset", {}));

describe("night mode switch model", () => {
  it("says what each state needs", () => {
    assert.equal(nightModeStatus(undefined), "Checking…");
    assert.equal(nightModeStatus({}, "saving"), "Saving…");
    assert.equal(nightModeStatus({ supported: true, enabled: false }), "Keeps the light dark. Errors still show red.");
    assert.equal(nightModeStatus({ supported: true, enabled: true }), "Keeps the light dark. Errors still show red.");
  });

  it("no longer gates on the hub's supported flag; unreadable stays disabled", () => {
    // 3.0 is Linux 6.18 only: whatever the hub reports, a readable state offers the switch.
    assert.equal(nightModeStatus({ ok: true, supported: false, enabled: false }), "Keeps the light dark. Errors still show red.");
    assert.equal(nightModeDisabled({ ok: true, supported: false, enabled: false }), false);
    // a state that couldn't be read at all
    assert.equal(nightModeStatus(null), "Couldn't check this setting");
    assert.equal(nightModeDisabled(null), true);
    assert.equal(nightModeDisabled(undefined), true);
  });

  it("is on offer only when readable and idle", () => {
    assert.equal(nightModeDisabled({ supported: true, enabled: false }), false);
    assert.equal(nightModeDisabled({ supported: true, enabled: true }), false);
    assert.equal(nightModeDisabled({ supported: true, enabled: true }, "saving"), true);
  });
});

describe("simulator /api/night-mode", () => {
  it("advertises the capability only with the driver", async () => {
    let version = await (await fetch(`${BASE}/api/version`)).json();
    assert.ok(version.features.includes("night-mode"));
    await post("/api/sim/night-mode", { supported: false });
    version = await (await fetch(`${BASE}/api/version`)).json();
    assert.ok(!version.features.includes("night-mode"));
  });

  it("reads and sets the switch, and keeps it", async () => {
    let state = await (await fetch(`${BASE}/api/night-mode`)).json();
    assert.deepEqual({ ok: state.ok, supported: state.supported, enabled: state.enabled, find: state.findSupported },
      { ok: true, supported: true, enabled: false, find: true });
    let res = await post("/api/night-mode", { enabled: true });
    assert.equal(res.status, 200);
    state = await res.json();
    assert.equal(state.enabled, true);
    state = await (await fetch(`${BASE}/api/night-mode`)).json();
    assert.equal(state.enabled, true);
    res = await post("/api/night-mode", { enabled: false });
    assert.equal((await res.json()).enabled, false);
  });

  it("refuses a bad body, and a hub without the driver", async () => {
    let res = await post("/api/night-mode", { enabled: "yes" });
    assert.equal(res.status, 400);
    res = await post("/api/night-mode", {});
    assert.equal(res.status, 400);
    await post("/api/sim/night-mode", { supported: false });
    const state = await (await fetch(`${BASE}/api/night-mode`)).json();
    assert.deepEqual({ supported: state.supported, enabled: state.enabled, find: state.findSupported },
      { supported: false, enabled: false, find: false });
    res = await post("/api/night-mode", { enabled: true });
    assert.equal(res.status, 409);
  });

  it("refuses a cross-site form post like the other JSON routes", async () => {
    const res = await fetch(`${BASE}/api/night-mode`, {
      method: "POST",
      headers: { "Content-Type": "text/plain", Origin: "https://example.com" },
      body: JSON.stringify({ enabled: true }),
    });
    assert.ok(res.status === 403 || res.status === 415, `status ${res.status}`);
    const state = await (await fetch(`${BASE}/api/night-mode`)).json();
    assert.equal(state.enabled, false);
  });
});
