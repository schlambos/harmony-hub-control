// The stock sleep timer in the simulator, like codex_webui's /api/sleep-timer: set, replace,
// cancel, read, the 409 while nothing runs, and the same-origin rule.
import { describe, it, before, after, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 19190 + Math.floor(Math.random() * 90);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;

const send = (method, path, body, headers = { "Content-Type": "application/json" }) =>
  fetch(`${BASE}${path}`, { method, headers, body: body === undefined ? undefined : JSON.stringify(body) });
const json = async (response) => response.json();
const startActivity = () => fetch(`${BASE}/api/activity-run`, {
  method: "POST",
  headers: { "Content-Type": "application/x-www-form-urlencoded" },
  body: "activityId=-1",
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
beforeEach(() => send("POST", "/api/sim/reset", {}));

async function runFirstActivity() {
  const config = await json(await fetch(`${BASE}/api/activity-config`));
  const id = String(config.activityList.Activities.find((a) => a["Id-"] !== -1)["Id-"]);
  const run = await fetch(`${BASE}/api/activity-run`, {
    method: "POST",
    headers: { "Content-Type": "application/x-www-form-urlencoded" },
    body: `activityId=${id}`,
  });
  assert.equal(run.status, 200);
  return id;
}

describe("sleep timer in the simulator", () => {
  it("reads off when nothing is set", async () => {
    await runFirstActivity();
    const res = await send("GET", "/api/sleep-timer");
    assert.equal(res.status, 200);
    assert.deepEqual(await json(res), { ok: true, state: "off" });
  });

  it("sets a timer and reads it back with the remaining seconds", async () => {
    await runFirstActivity();
    const set = await send("POST", "/api/sleep-timer", { minutes: 30 });
    assert.equal(set.status, 200);
    const body = await json(set);
    assert.equal(body.state, "on");
    assert.ok(body.remainingSeconds > 1790 && body.remainingSeconds <= 1800);
    const read = await json(await send("GET", "/api/sleep-timer"));
    assert.equal(read.state, "on");
    assert.equal(read.timerId, body.timerId);
  });

  it("replaces a running timer with a new id and end", async () => {
    await runFirstActivity();
    const first = await json(await send("POST", "/api/sleep-timer", { minutes: 15 }));
    const second = await json(await send("POST", "/api/sleep-timer", { minutes: 60 }));
    assert.notEqual(second.timerId, first.timerId);
    assert.ok(second.remainingSeconds > 3590);
  });

  it("cancels with DELETE", async () => {
    await runFirstActivity();
    await send("POST", "/api/sleep-timer", { minutes: 30 });
    const del = await send("DELETE", "/api/sleep-timer", {});
    assert.equal(del.status, 200);
    assert.equal((await json(del)).state, "off");
    assert.equal((await json(await send("GET", "/api/sleep-timer"))).state, "off");
  });

  it("refuses to cancel a timer that isn't set", async () => {
    await runFirstActivity();
    const del = await send("DELETE", "/api/sleep-timer", {});
    assert.equal(del.status, 409);
    assert.equal((await json(del)).error, "Timer is not set.");
  });

  it("refuses while no activity is running", async () => {
    const set = await send("POST", "/api/sleep-timer", { minutes: 30 });
    assert.equal(set.status, 409);
    assert.equal((await json(set)).error, "Activity is not running.");
  });

  it("ending the activity cancels the timer", async () => {
    await runFirstActivity();
    await send("POST", "/api/sleep-timer", { minutes: 30 });
    await startActivity();
    assert.equal((await json(await send("GET", "/api/sleep-timer"))).state, "off");
    await runFirstActivity();
    assert.equal((await json(await send("GET", "/api/sleep-timer"))).state, "off");
  });

  it("takes only whole minutes from 1 to 240", async () => {
    await runFirstActivity();
    for (const minutes of [0, 241, -1, 1.5, "30", null]) {
      const res = await send("POST", "/api/sleep-timer", { minutes });
      assert.equal(res.status, 400, JSON.stringify(minutes));
    }
    assert.equal((await send("POST", "/api/sleep-timer", { minutes: 240 })).status, 200);
    assert.equal((await send("POST", "/api/sleep-timer", { minutes: 1 })).status, 200);
  });

  it("changes only from the hub's own page with a JSON body", async () => {
    await runFirstActivity();
    const plain = await send("POST", "/api/sleep-timer", { minutes: 30 }, { "Content-Type": "text/plain" });
    assert.equal(plain.status, 403);
    const cross = await send("POST", "/api/sleep-timer", { minutes: 30 }, { "Content-Type": "application/json", Origin: "http://evil.example" });
    assert.equal(cross.status, 403);
    const crossDelete = await send("DELETE", "/api/sleep-timer", {}, { "Content-Type": "application/json", Origin: "http://evil.example" });
    assert.equal(crossDelete.status, 403);
    assert.equal((await json(await send("GET", "/api/sleep-timer"))).state, "off");
  });
});
