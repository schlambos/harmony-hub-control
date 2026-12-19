// The Remote setup diagnostics card's logic (views/remote-diagnostics.js) with a
// fake hub and fake timers: polling while a capture runs, the page's own
// background polling held for exactly that long, and the file to download.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { createDiagnosticsController, HOLD_REASON, MAX_FAILURES, REPAIR_MAX_POLLS, REPAIR_POLL_MS } from "../public/js/views/remote-diagnostics.js";
import { DIAGNOSTICS_POLL_MS } from "../public/js/views/remotes-model.js";
import { pausePolling, pollStateDigest, pollingPaused, resumePolling } from "../public/js/state.js";

const idle = () => ({
  ok: true,
  melodious: "2.6.0-rc1",
  firmware: "4.15.600",
  checks: {
    remotes: { read: true, pairingOpen: false, paired: [{ slot: 2, equadId: "16417", skinId: "112" }], screenRemotes: 1 },
    multiRemote: { enabled: false, active: false },
    twoScreen: "off",
    preferences: { read: true, mode: "number3", accountId: "present", discoveryServer: "stock" },
    statedigest: { read: true, isSetupComplete: "true", mode: "number3", accountId: "present", discoveryServer: "stock" },
    context: { present: true, indexed: true, setupSessionType0: "yes" },
  },
  capture: { state: "idle", startedAt: 0, elapsedSeconds: 0, maxSeconds: 300, remainingSeconds: 300, bytes: 0, maxBytes: 65536, lines: 0, markerSeen: false },
  events: { asked: false, answered: false, syncStarted: false, syncEnded: false, failed: 0, linkLoss: 0, linkEstablished: 0 },
  verdict: { code: "ready", title: "The hub's setup looks right", detail: "Start the check." },
});

/* The hub skips the radio while a capture runs. */
const running = (over = {}) => {
  const s = idle();
  s.checks.remotes = { read: false, pairingOpen: false, skipped: true };
  s.capture = { ...s.capture, state: "running", startedAt: 1, elapsedSeconds: 3, remainingSeconds: 297, lines: 2 };
  s.verdict = { code: "waiting", title: "Waiting for the remote", detail: "Lift it." };
  return Object.assign(s, over);
};

const finished = (state, verdict) => {
  const s = idle();
  s.checks.remotes = { read: true, pairingOpen: false, paired: [], screenRemotes: 0 };
  s.capture = { ...s.capture, state, elapsedSeconds: 300, remainingSeconds: 0, lines: 9 };
  s.verdict = verdict ?? { code: "never_asked", title: "The remote never asked the hub for its setup", detail: "Restart it." };
  return s;
};

/* A hub that answers from a queue, and a clock that moves only when told. */
function rig({ gets = [], posts = [], repairs = [], checks = [] } = {}) {
  const log = [];
  const timers = [];
  let nextTimer = 0;
  const getQueue = [...gets];
  const postQueue = [...posts];
  const repairQueue = [...repairs];
  const checkQueue = [...checks];
  const api = {
    async checkRemote() {
      log.push("post:check_remote");
      if (!checkQueue.length) throw new Error("no answer queued");
      const next = checkQueue.length > 1 ? checkQueue.shift() : checkQueue[0];
      if (next instanceof Error) throw next;
      return structuredClone(next);
    },
    async repairHubSetup() {
      log.push("post:repair_hub_setup");
      if (!repairQueue.length) throw new Error("no answer queued");
      const next = repairQueue.length > 1 ? repairQueue.shift() : repairQueue[0];
      if (next instanceof Error) throw next;
      return structuredClone(next);
    },
    async getRemoteDiagnostics(opts = {}) {
      log.push(opts.lines ? "get:lines" : "get");
      if (!getQueue.length) throw new Error("no answer queued");
      const next = getQueue.length > 1 ? getQueue.shift() : getQueue[0];
      if (next instanceof Error) throw next;
      return structuredClone(next);
    },
    async setRemoteDiagnostics(action, opts = {}) {
      log.push(`post:${action}${opts.restart ? ":restart" : ""}`);
      if (!postQueue.length) throw new Error("no answer queued");
      const next = postQueue.length > 1 ? postQueue.shift() : postQueue[0];
      if (next instanceof Error) throw next;
      return structuredClone(next);
    },
  };
  const changes = [];
  const controller = createDiagnosticsController({
    api,
    pausePolling: (reason) => log.push(`pause:${reason}`),
    resumePolling: (reason) => log.push(`resume:${reason}`),
    setTimer: (fn, ms) => { const id = ++nextTimer; timers.push({ id, fn, ms }); return id; },
    clearTimer: (id) => { const i = timers.findIndex((t) => t.id === id); if (i >= 0) timers.splice(i, 1); },
    now: () => new Date(Date.UTC(2026, 11, 11, 9, 5, 7)),
    onChange: () => changes.push(controller.state.snapshot?.capture?.state ?? controller.state.snapshot),
  });
  /* Runs the one waiting timer (its callback is async) and lets it settle. */
  const tick = async () => {
    const t = timers.shift();
    assert.ok(t, "no timer was waiting");
    await t.fn();
  };
  return { controller, log, timers, tick, changes, api };
}

describe("diagnostics controller", () => {
  it("reads the hub once and leaves polling alone while nothing runs", async () => {
    const { controller, log, timers } = rig({ gets: [idle()] });
    assert.equal(controller.state.snapshot, undefined);
    await controller.load();
    assert.deepEqual(log, ["get"]);
    assert.equal(controller.state.snapshot.verdict.code, "ready");
    assert.equal(controller.state.busy, "");
    assert.equal(timers.length, 0);
  });

  it("says an older hub has no diagnostics (404), and that a failed read is a failed read", async () => {
    const old = Object.assign(new Error("not found"), { status: 404 });
    let r = rig({ gets: [old] });
    await r.controller.load();
    assert.equal(r.controller.state.snapshot, false);
    assert.equal(r.controller.state.error, "");
    r = rig({ gets: [Object.assign(new Error("Sim server not reachable"), { status: 0 })] });
    await r.controller.load();
    assert.equal(r.controller.state.snapshot, null);
    assert.equal(r.controller.state.error, "Sim server not reachable");
  });

  it("holds the page's polling BEFORE it asks the hub to start, so none of it lands in the log", async () => {
    const { controller, log, timers } = rig({ gets: [idle()], posts: [{ ...running(), action: "start", started: true, alreadyRunning: false }] });
    await controller.load();
    log.length = 0;
    await controller.start();
    assert.deepEqual(log, [`pause:${HOLD_REASON}`, "post:start"]);
    assert.equal(controller.state.snapshot.capture.state, "running");
    assert.equal(controller.running(), true);
    assert.equal(timers.length, 1);
    assert.equal(timers[0].ms, DIAGNOSTICS_POLL_MS);
  });

  it("polls every two seconds while the capture runs, then lets the page's polling go", async () => {
    const r = rig({
      gets: [idle(), running({ verdict: { code: "waiting_for_sync", title: "t", detail: "d" } }), running({ verdict: { code: "syncing", title: "t", detail: "d" } }), finished("timeout", { code: "completed", title: "Setup and sync completed", detail: "ok" })],
      posts: [{ ...running(), action: "start", started: true }],
    });
    await r.controller.load();
    await r.controller.start();
    r.log.length = 0;
    await r.tick();
    assert.equal(r.controller.state.snapshot.verdict.code, "waiting_for_sync");
    assert.equal(r.timers.length, 1, "keeps polling");
    await r.tick();
    assert.equal(r.controller.state.snapshot.verdict.code, "syncing");
    assert.equal(r.timers.length, 1);
    assert.deepEqual(r.log, ["get", "get"], "only reads, and never a resume while it runs");
    await r.tick();
    assert.equal(r.controller.state.snapshot.verdict.code, "completed");
    assert.equal(r.controller.running(), false);
    assert.equal(r.timers.length, 0, "stops polling once the capture is over");
    assert.deepEqual(r.log, ["get", "get", "get", `resume:${HOLD_REASON}`]);
  });

  it("lets go for each way a capture ends: timeout, the remote finishing, full, error, stopped", async () => {
    for (const state of ["timeout", "done", "capped", "error", "stopped"]) {
      const r = rig({ gets: [idle(), finished(state)], posts: [running()] });
      await r.controller.load();
      await r.controller.start();
      await r.tick();
      assert.equal(r.controller.state.snapshot.capture.state, state);
      assert.equal(r.timers.length, 0, state);
      assert.equal(r.log.filter((l) => l.startsWith("resume")).length, 1, state);
    }
  });

  it("keeps the slot table it read before the check, since the hub skips the radio while one runs", async () => {
    const r = rig({ gets: [idle(), running()], posts: [running()] });
    await r.controller.load();
    await r.controller.start();
    assert.equal(r.controller.state.snapshot.checks.remotes.read, true);
    assert.equal(r.controller.state.snapshot.checks.remotes.paired[0].equadId, "16417");
    await r.tick();
    assert.equal(r.controller.state.snapshot.checks.remotes.paired[0].equadId, "16417");
  });

  it("opens on a hub whose capture is already running: polls and holds at once", async () => {
    const r = rig({ gets: [running()] });
    await r.controller.load();
    assert.deepEqual(r.log, ["get", `pause:${HOLD_REASON}`]);
    assert.equal(r.timers.length, 1);
  });

  it("survives one dropped read, and gives up after three in a row with the page's polling released", async () => {
    const drop = Object.assign(new Error("Sim server not reachable"), { status: 0 });
    let r = rig({ gets: [idle(), drop, running()], posts: [running()] });
    await r.controller.load();
    await r.controller.start();
    await r.tick();
    assert.equal(r.controller.state.failures, 1);
    assert.equal(r.timers.length, 1, "still polling after one failure");
    await r.tick();
    assert.equal(r.controller.state.failures, 0, "a good read starts the count again");

    r = rig({ gets: [idle(), drop], posts: [running()] });
    await r.controller.load();
    await r.controller.start();
    for (let i = 0; i < MAX_FAILURES; i++) await r.tick();
    assert.equal(r.timers.length, 0);
    assert.match(r.controller.state.error, /lost contact with the hub/);
    assert.equal(r.log.filter((l) => l.startsWith("resume")).length, 1);
  });

  it("stops the capture on request and reads the answer", async () => {
    const stopped = finished("stopped", { code: "never_asked", title: "The remote never asked the hub for its setup", detail: "Restart it." });
    const r = rig({ gets: [idle()], posts: [running(), stopped] });
    await r.controller.load();
    await r.controller.start();
    r.log.length = 0;
    await r.controller.stop();
    assert.deepEqual(r.log, ["post:stop", `resume:${HOLD_REASON}`]);
    assert.equal(r.controller.state.snapshot.capture.state, "stopped");
    assert.equal(r.timers.length, 0);
  });

  it("keeps watching when a stop fails and the capture is still running", async () => {
    const r = rig({ gets: [idle(), running()], posts: [running(), Object.assign(new Error("The capture wouldn't stop."), { status: 500 })] });
    await r.controller.load();
    await r.controller.start();
    await r.controller.stop();
    assert.equal(r.controller.state.error, "The capture wouldn't stop.");
    assert.equal(r.controller.running(), true);
    assert.equal(r.timers.length, 1);
    assert.equal(r.log.filter((l) => l.startsWith("resume")).length, 0);
  });

  it("sends restart to start over, and drops the hold if the hub refuses to start", async () => {
    let r = rig({ gets: [idle()], posts: [running()] });
    await r.controller.load();
    await r.controller.start({ restart: true });
    assert.ok(r.log.includes("post:start:restart"));

    r = rig({ gets: [idle()], posts: [Object.assign(new Error("The hub couldn't start the capture."), { status: 500 })] });
    await r.controller.load();
    await r.controller.start();
    assert.equal(r.controller.state.error, "The hub couldn't start the capture.");
    assert.equal(r.controller.running(), false);
    assert.deepEqual(r.log.filter((l) => l.startsWith("pause") || l.startsWith("resume")), [`pause:${HOLD_REASON}`, `resume:${HOLD_REASON}`]);
  });

  it("ignores a second click while the first is being sent", async () => {
    const r = rig({ gets: [idle()], posts: [running()] });
    await r.controller.load();
    const first = r.controller.start();
    await r.controller.start();
    await first;
    assert.equal(r.log.filter((l) => l === "post:start").length, 1);
  });

  it("builds the file from a fresh read that has the captured lines", async () => {
    const withLines = { ...finished("stopped", { code: "stopped_before_sync", title: "The hub answered, then the remote stopped", detail: "d" }), lines: ["codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200", "from 192.0.2.44"] };
    const r = rig({ gets: [idle(), withLines] });
    await r.controller.load();
    r.log.length = 0;
    const file = await r.controller.report();
    assert.deepEqual(r.log, ["get:lines"]);
    assert.equal(file.filename, "melodious-remote-setup-20261211-090507.txt");
    assert.match(file.text, /Verdict: The hub answered, then the remote stopped \(stopped_before_sync\)/);
    assert.match(file.text, /getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200/);
    assert.ok(!file.text.includes("192.0.2.44"), "the file must not hold an address");
    assert.match(file.text, /from <ip>/);
    assert.equal(r.controller.state.busy, "");
  });

  it("builds the file while a capture runs, without disturbing polling", async () => {
    const r = rig({ gets: [running(), { ...running(), lines: ["line one"] }], posts: [] });
    await r.controller.load();
    const file = await r.controller.report();
    assert.match(file.text, /line one/);
    assert.equal(r.timers.length, 1);
  });

  it("reports a failed download and returns nothing", async () => {
    const r = rig({ gets: [idle(), Object.assign(new Error("The hub didn't answer."), { status: 0 })] });
    await r.controller.load();
    assert.equal(await r.controller.report(), null);
    assert.equal(r.controller.state.error, "The hub didn't answer.");
    assert.equal(r.controller.state.busy, "");
  });

  it("lets go of everything when it is disposed, and ignores answers that arrive afterwards", async () => {
    const r = rig({ gets: [idle(), running()], posts: [running()] });
    await r.controller.load();
    await r.controller.start();
    const pending = r.timers[0];
    r.controller.dispose();
    assert.equal(r.timers.length, 0);
    assert.equal(r.log.filter((l) => l.startsWith("resume")).length, 1);
    const before = r.changes.length;
    await pending.fn();
    assert.equal(r.changes.length, before, "a poll after dispose changed nothing");
  });
});

describe("diagnostics controller: remote read-back", () => {
  const sample = {
    status: "ok",
    message: "One point-in-time sample",
    divergence: { index: { match: "yes", matched: 1, resources: [] } },
  };

  it("reads the remote only on the explicit check and includes that sample in the report", async () => {
    const r = rig({ gets: [idle(), { ...idle(), lines: [] }], checks: [{ ok: true, action: "check_remote", remote: sample }] });
    await r.controller.load();
    assert.deepEqual(r.log, ["get"]);
    await r.controller.checkRemote();
    assert.equal(r.controller.state.remote.status, "ok");
    assert.equal(r.log.filter((line) => line === "post:check_remote").length, 1);
    const file = await r.controller.report();
    assert.match(file.text, /Remote read-back/);
    assert.match(file.text, /One point-in-time sample/);
    assert.equal(r.log.filter((line) => line === "post:check_remote").length, 1, "the report must not start another remote read");
  });

  it("does not check on capture polls or while a capture is running", async () => {
    const r = rig({ gets: [running(), running()], posts: [running()], checks: [{ ok: true, remote: sample }] });
    await r.controller.load();
    await r.controller.start();
    await r.tick();
    await r.controller.checkRemote();
    assert.equal(r.log.filter((line) => line === "post:check_remote").length, 0);
  });

  it("keeps a failed check unknown and shows the error", async () => {
    const r = rig({ gets: [idle()], checks: [Object.assign(new Error("check failed"), { status: 500 })] });
    await r.controller.load();
    await r.controller.checkRemote();
    assert.equal(r.controller.state.remote, null);
    assert.equal(r.controller.state.error, "check failed");
    assert.equal(r.controller.state.busy, "");
  });
});

/* #278: a hub left in mode 2, and "Repair hub setup". */
const mode2 = (uptime = 4000) => {
  const s = idle();
  s.hub = { uptimeSeconds: uptime, restartedRecently: false };
  s.checks.preferences = { read: true, mode: "number2", accountId: "present", discoveryServer: "stock" };
  s.checks.statedigest = { read: true, isSetupComplete: "false", mode: "number2", accountId: "present", discoveryServer: "stock" };
  s.checks.context = { present: false, indexed: false, setupSessionType0: "unknown" };
  s.verdict = {
    code: "hub_state_invalid",
    title: "The hub's saved setup is not valid",
    detail: "The hub's setup mode is 2. Repair hub setup saves a copy.",
    repair: { kind: "mode2", available: true, backup: "preferences.mode2.bak", steps: ["Save a copy.", "Change 2 to 3.", "Restart the hub once."], keeps: "Nothing else changes." },
  };
  return s;
};
const repaired = (uptime = 15) => {
  const s = idle();
  s.hub = { uptimeSeconds: uptime, restartedRecently: true };
  return s;
};
const repairReply = { ok: true, action: "repair_hub_setup", repaired: true, backup: "preferences.mode2.bak", rebooting: true, message: "The hub is restarting." };

describe("diagnostics controller: Repair hub setup (#278)", () => {
  it("sends the repair once, then asks every ten seconds whether the hub is back", async () => {
    const r = rig({ gets: [mode2()], repairs: [repairReply] });
    await r.controller.load();
    log: {
      await r.controller.repair();
      assert.ok(r.log.includes("post:repair_hub_setup"));
    }
    assert.equal(r.controller.state.busy, "");
    assert.equal(r.controller.state.repaired.phase, "restarting");
    assert.equal(r.controller.state.repaired.backup, "preferences.mode2.bak");
    assert.equal(r.timers.length, 1);
    assert.equal(r.timers[0].ms, REPAIR_POLL_MS);
  });

  it("is back when a read fails (the hub went down) and then answers", async () => {
    const down = Object.assign(new Error("The hub didn't answer."), { status: 0 });
    const r = rig({ gets: [mode2(), down, repaired(400)], repairs: [repairReply] });
    await r.controller.load();
    await r.controller.repair();
    await r.tick();
    assert.equal(r.controller.state.repaired.phase, "restarting", "still restarting while it is down");
    assert.equal(r.controller.state.repaired.sawDown, true);
    assert.equal(r.timers.length, 1);
    await r.tick();
    assert.equal(r.controller.state.repaired.phase, "back");
    assert.equal(r.controller.state.snapshot.hub.uptimeSeconds, 400);
    assert.equal(r.timers.length, 0, "nothing keeps polling once the hub is back and nothing runs");
  });

  it("is back when the hub answers with a smaller uptime (it restarted between two reads)", async () => {
    const r = rig({ gets: [mode2(4000), repaired(30)], repairs: [repairReply] });
    await r.controller.load();
    await r.controller.repair();
    await r.tick();
    assert.equal(r.controller.state.repaired.phase, "back");
  });

  it("does not call the hub back while it still answers with the uptime it had", async () => {
    /* The restart starts about three seconds after the answer: a read in that gap is the old hub. */
    const r = rig({ gets: [mode2(4000), mode2(4010)], repairs: [repairReply] });
    await r.controller.load();
    await r.controller.repair();
    await r.tick();
    assert.equal(r.controller.state.repaired.phase, "restarting");
    assert.equal(r.timers.length, 1);
  });

  it("says the hub is late after a bounded number of reads, and stops polling", async () => {
    const down = Object.assign(new Error("The hub didn't answer."), { status: 0 });
    const r = rig({ gets: [mode2(), down], repairs: [repairReply] });
    await r.controller.load();
    await r.controller.repair();
    for (let i = 0; i < REPAIR_MAX_POLLS; i++) await r.tick();
    assert.equal(r.controller.state.repaired.phase, "late");
    assert.equal(r.timers.length, 0);
  });

  it("shows the hub's refusal and keeps nothing as repaired", async () => {
    const refused = Object.assign(new Error("The cloud blocker is off. Nothing was changed."), { status: 409 });
    const r = rig({ gets: [mode2()], repairs: [refused] });
    await r.controller.load();
    await r.controller.repair();
    assert.equal(r.controller.state.error, "The cloud blocker is off. Nothing was changed.");
    assert.equal(r.controller.state.repaired, null);
    assert.equal(r.controller.state.busy, "");
    assert.equal(r.timers.length, 0);
  });

  it("ignores a second press while one is being sent, and a press while a capture runs", async () => {
    const r = rig({ gets: [mode2()], repairs: [repairReply] });
    await r.controller.load();
    const first = r.controller.repair();
    await r.controller.repair();
    await first;
    assert.equal(r.log.filter((l) => l === "post:repair_hub_setup").length, 1);

    const busy = rig({ gets: [running()], repairs: [repairReply] });
    await busy.controller.load();
    await busy.controller.repair();
    assert.equal(busy.log.filter((l) => l === "post:repair_hub_setup").length, 0);
  });

  it("clears the notice when the person reads the hub again, and keeps it while restarting", async () => {
    const r = rig({ gets: [mode2(4000), repaired(20), idle()], repairs: [repairReply] });
    await r.controller.load();
    await r.controller.repair();
    await r.tick();
    assert.equal(r.controller.state.repaired.phase, "back");
    await r.controller.load();
    assert.equal(r.controller.state.repaired, null);

    const waiting = rig({ gets: [mode2(), mode2()], repairs: [repairReply] });
    await waiting.controller.load();
    await waiting.controller.repair();
    await waiting.controller.load();
    assert.equal(waiting.controller.state.repaired.phase, "restarting", "a read while restarting does not hide the notice");
  });

  it("stops asking when it is disposed", async () => {
    const r = rig({ gets: [mode2(), repaired(5)], repairs: [repairReply] });
    await r.controller.load();
    await r.controller.repair();
    assert.equal(r.timers.length, 1);
    r.controller.dispose();
    assert.equal(r.timers.length, 0);
  });
});

describe("pausing the page's background polling", () => {
  it("makes pollStateDigest stand still while held, and carries on when released", async () => {
    const original = globalThis.fetch;
    let calls = 0;
    globalThis.fetch = async () => {
      calls += 1;
      return { ok: true, status: 200, text: async () => JSON.stringify({ ok: true, changed: false }) };
    };
    try {
      assert.equal(pollingPaused(), false);
      pausePolling("remote-diagnostics");
      assert.equal(pollingPaused(), true);
      assert.equal(await pollStateDigest(), false);
      assert.equal(calls, 0, "a held poll must not reach the hub");
      pausePolling("something-else");
      resumePolling("remote-diagnostics");
      assert.equal(pollingPaused(), true, "still held by the other reason");
      await pollStateDigest();
      assert.equal(calls, 0);
      resumePolling("something-else");
      assert.equal(pollingPaused(), false);
      await pollStateDigest();
      assert.ok(calls >= 1, "polling resumed");
      resumePolling("never-held");
      assert.equal(pollingPaused(), false);
    } finally {
      globalThis.fetch = original;
    }
  });
});
