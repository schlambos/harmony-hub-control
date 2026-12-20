// The simulator's /api/remotes/diagnostics behaves like codex_webui's
// (routes_remote_diag.c): the saved setup, a capture that runs and ends by
// itself, one at a time, and a verdict.
import { describe, it, before, after, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 18990 + Math.floor(Math.random() * 9);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;

const post = (path, body, headers = {}) => fetch(`${BASE}${path}`, {
  method: "POST",
  headers: { "Content-Type": "application/json", ...headers },
  body: typeof body === "string" ? body : JSON.stringify(body),
});
const diag = async (query = "") => (await fetch(`${BASE}/api/remotes/diagnostics${query}`)).json();
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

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

describe("simulator remote setup diagnostics", () => {
  it("answers with the saved setup, the paired remotes, the capture and a verdict, and no ids", async () => {
    const body = await diag();
    assert.equal(body.ok, true);
    assert.equal(body.api, 1);
    assert.equal(typeof body.melodious, "string");
    assert.equal(typeof body.firmware, "string");
    assert.deepEqual(body.checks.preferences, { read: true, mode: "number3", accountId: "present", discoveryServer: "stock" });
    assert.equal(body.checks.statedigest.isSetupComplete, "true");
    assert.deepEqual(body.checks.context, { present: true, indexed: true, setupSessionType0: "yes" });
    assert.equal(body.checks.remotes.read, true);
    assert.deepEqual(body.checks.remotes.paired.map((p) => p.equadId), ["16414", "16417"]);
    assert.equal(body.capture.state, "idle");
    assert.equal(body.capture.maxSeconds, 300);
    assert.equal(body.capture.maxBytes, 65536);
    assert.equal(body.verdict.code, "ready");
    assert.equal(body.lines, undefined);
    assert.ok(!/RFID|rfid|authToken|webhook/i.test(JSON.stringify(body)));
  });

  it("starts one capture at a time, and starts over only when asked", async () => {
    const first = await (await post("/api/remotes/diagnostics", { action: "start" })).json();
    assert.equal(first.action, "start");
    assert.equal(first.started, true);
    assert.equal(first.alreadyRunning, false);
    assert.equal(first.capture.state, "running");
    const second = await (await post("/api/remotes/diagnostics", { action: "start" })).json();
    assert.equal(second.started, false);
    assert.equal(second.alreadyRunning, true);
    const again = await (await post("/api/remotes/diagnostics", { action: "start", restart: true })).json();
    assert.equal(again.started, true);
    assert.equal(again.alreadyRunning, false);
  });

  it("skips the radio while a capture runs, like the hub", async () => {
    await post("/api/remotes/diagnostics", { action: "start" });
    const body = await diag();
    assert.deepEqual(body.checks.remotes, { read: false, pairingOpen: false, skipped: true });
  });

  it("plays a remote that finishes its setup: waiting, then syncing, then completed, with the captured lines", async () => {
    await post("/api/sim/diagnostics", { scenario: "completed", maxMs: 30000 });
    await post("/api/remotes/diagnostics", { action: "start" });
    const seen = new Set();
    let last;
    for (let i = 0; i < 40 && last?.verdict.code !== "completed"; i++) {
      last = await diag();
      seen.add(last.verdict.code);
      await sleep(150);
    }
    assert.equal(last.verdict.code, "completed");
    assert.ok(seen.has("waiting") || seen.has("waiting_for_sync"), `saw ${[...seen]}`);
    assert.equal(last.events.syncEnded, true);
    // The check ends itself shortly after the sync does, long before its limit.
    await sleep(1300);
    const ended = await diag();
    assert.equal(ended.capture.state, "done");
    assert.ok(ended.capture.elapsedSeconds < 30);
    assert.equal(ended.verdict.code, "completed");
    const withLines = await diag("?lines=1");
    assert.ok(withLines.lines.some((l) => /getProvisionInfo ltcp mode=3/.test(l)));
    assert.ok(withLines.lines.every((l) => !/@|\b\d+\.\d+\.\d+\.\d+\b/.test(l)));
  });

  it("ends a capture by itself at its limit, and on request", async () => {
    await post("/api/sim/diagnostics", { scenario: "never_asked", maxMs: 700 });
    await post("/api/remotes/diagnostics", { action: "start" });
    assert.equal((await diag()).verdict.code, "waiting");
    await sleep(900);
    const done = await diag();
    assert.equal(done.capture.state, "timeout");
    assert.equal(done.verdict.code, "never_asked");
    assert.equal(done.checks.remotes.read, true);

    await post("/api/sim/diagnostics", { scenario: "stopped_before_sync", maxMs: 30000 });
    await post("/api/remotes/diagnostics", { action: "start" });
    await sleep(1300);
    assert.equal((await diag()).verdict.code, "waiting_for_sync");
    const stopped = await (await post("/api/remotes/diagnostics", { action: "stop" })).json();
    assert.equal(stopped.capture.state, "stopped");
    assert.equal(stopped.verdict.code, "stopped_before_sync");
    // Stopping when nothing runs is fine.
    assert.equal((await post("/api/remotes/diagnostics", { action: "stop" })).status, 200);
  });

  it("tells a remote that was told nothing changed apart from one that stopped (#525)", async () => {
    await post("/api/sim/diagnostics", { scenario: "unchanged_no_sync", maxMs: 30000 });
    await post("/api/remotes/diagnostics", { action: "start" });
    await sleep(2600);
    const body = await (await post("/api/remotes/diagnostics", { action: "stop" })).json();
    assert.equal(body.verdict.code, "unchanged_no_sync");
    assert.equal(body.events.digestReply, 304);
    assert.equal(body.events.digestUnchanged, true);
    assert.equal(body.hub.restartedRecently, true);
    assert.ok(body.hub.uptimeSeconds >= 0 && body.hub.memTotalKb > 0);
  });

  it("puts a bad saved setup ahead of what the capture shows", async () => {
    await post("/api/sim/diagnostics", { saved: { mode: "string3" } });
    assert.equal((await diag()).verdict.code, "hub_state_invalid");
    await post("/api/sim/reset", {});
    await post("/api/sim/diagnostics", { saved: { discoveryServer: "custom" } });
    assert.equal((await diag()).verdict.code, "account_conflict");
  });

  it("refuses what the hub refuses: an unknown action, a form body, a cross-site page", async () => {
    const bad = await post("/api/remotes/diagnostics", { action: "explode" });
    assert.equal(bad.status, 400);
    assert.equal((await bad.json()).ok, false);
    const form = await fetch(`${BASE}/api/remotes/diagnostics`, {
      method: "POST",
      headers: { "Content-Type": "application/x-www-form-urlencoded" },
      body: "action=start",
    });
    assert.equal(form.status, 403);
    const cross = await post("/api/remotes/diagnostics", { action: "start" }, { Origin: "https://evil.example.invalid" });
    assert.equal(cross.status, 403);
    assert.equal((await diag()).capture.state, "idle", "a refused request must not start anything");
  });
});

/* #278: a hub that Logitech's cloud activated in mode 2, like routes_remote_diag.c. */
describe("simulator Repair hub setup (#278)", () => {
  const mode2 = { mode: "number2", isSetupComplete: "false", contextPresent: false, contextIndexed: false, setupSessionType0: "unknown" };
  const repair = (body = { action: "repair_hub_setup", confirm: true }, headers = {}) => post("/api/remotes/diagnostics", body, headers);

  it("offers the repair for mode 2 with the cloud blocker on, in the hub's own words", async () => {
    await post("/api/sim/diagnostics", { saved: mode2 });
    const body = await diag();
    assert.equal(body.checks.preferences.mode, "number2");
    assert.equal(body.verdict.code, "hub_state_invalid");
    assert.match(body.verdict.detail, /^The hub's setup mode is 2 \(a hub set up as an Extender\), and a remote needs the number 3\./);
    assert.match(body.verdict.detail, /Repair hub setup saves a copy of the hub's setup file as preferences\.mode2\.bak, changes the mode from 2 to 3 and restarts the hub once\./);
    assert.equal(body.verdict.repair.kind, "mode2");
    assert.equal(body.verdict.repair.available, true);
    assert.equal(body.verdict.repair.backup, "preferences.mode2.bak");
    assert.equal(body.verdict.repair.steps.length, 3);
    assert.ok(!/authToken|accountId":"[0-9]/i.test(JSON.stringify(body.verdict)));
  });

  it("does not offer it with the cloud blocker off, and says to turn it on first", async () => {
    await post("/api/sim/diagnostics", { saved: { ...mode2, cloudBlocker: false } });
    const body = await diag();
    assert.deepEqual(body.verdict.repair, { kind: "mode2", available: false, reason: "cloud_blocker_off" });
    assert.match(body.verdict.detail, /Turn the cloud blocker on in Settings, System first/);
    assert.ok(!/Repair hub setup saves/.test(body.verdict.detail));
    const refused = await repair();
    assert.equal(refused.status, 409);
    assert.match((await refused.json()).error, /cloud blocker is off.*Nothing was changed/);
    assert.equal((await diag()).checks.preferences.mode, "number2", "a refused repair changes nothing");
  });

  it("offers nothing for any other mode", async () => {
    for (const mode of ["number3", "string3", "missing", "other"]) {
      await post("/api/sim/reset", {});
      await post("/api/sim/diagnostics", { saved: { mode, isSetupComplete: "false" } });
      assert.equal((await diag()).verdict.repair, undefined, mode);
    }
  });

  it("needs confirm: true, and refuses any other shape of the request", async () => {
    await post("/api/sim/diagnostics", { saved: mode2 });
    for (const body of [{ action: "repair_hub_setup" }, { action: "repair_hub_setup", confirm: false }, { action: "repair_hub_setup", confirm: "true" }]) {
      const res = await repair(body);
      assert.equal(res.status, 400, JSON.stringify(body));
      assert.match((await res.json()).error, /confirm/);
    }
    const cross = await repair(undefined, { Origin: "https://evil.example.invalid" });
    assert.equal(cross.status, 403);
    assert.equal((await diag()).checks.preferences.mode, "number2", "nothing was changed");
  });

  it("repairs: mode 3, the setup seeded, the hub reporting a fresh restart, and a second request has nothing to do", async () => {
    await post("/api/sim/diagnostics", { saved: mode2 });
    const res = await repair();
    assert.equal(res.status, 200);
    const reply = await res.json();
    assert.equal(reply.ok, true);
    assert.equal(reply.repaired, true);
    assert.equal(reply.backup, "preferences.mode2.bak");
    assert.equal(reply.rebooting, true);
    assert.match(reply.message, /back in about two minutes/);
    const body = await diag();
    assert.equal(body.checks.preferences.mode, "number3");
    assert.equal(body.checks.statedigest.isSetupComplete, "true");
    assert.deepEqual(body.checks.context, { present: true, indexed: true, setupSessionType0: "yes" });
    assert.equal(body.verdict.code, "ready");
    assert.equal(body.verdict.repair, undefined);
    assert.equal(body.hub.restartedRecently, true);
    assert.ok(body.hub.uptimeSeconds < 60, "the restarted hub reports a short uptime");
    const again = await repair();
    assert.equal(again.status, 409);
    assert.match((await again.json()).error, /not the number 2/);
  });

  it("is unreachable for a while after the repair when asked to play the restart", async () => {
    await post("/api/sim/diagnostics", { saved: mode2, restartMs: 700 });
    assert.equal((await repair()).status, 200);
    await assert.rejects(diag(), "the restarting hub does not answer");
    await sleep(900);
    assert.equal((await diag()).checks.preferences.mode, "number3");
  });
});
