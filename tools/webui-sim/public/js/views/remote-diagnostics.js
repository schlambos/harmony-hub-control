/* The Remote setup diagnostics card's logic (Settings -> Remotes, #422, #380,
   #278), apart from drawing it: reading the hub's answer, starting and
   stopping the 5-minute capture, polling while it runs, holding the page's
   background polling still for as long as it does, and building the file to
   download. views/remotes.js renders `state`. Everything outside the page
   (the api, the polling hold, the timer) is passed in, so it runs under test
   with none of them.

   While a capture runs the hub follows its log (logread -f). The web app's own
   status poll writes lines into that log every few seconds, so the page holds
   that poll before it asks the hub to start, reads only files on the hub
   every two seconds, and lets the poll go again when the capture is over. */

import { DIAGNOSTICS_POLL_MS, buildDiagnosticsReport, diagnosticsPollDelay } from "./remotes-model.js";

export const HOLD_REASON = "remote-diagnostics";
/** Failed reads in a row before the page gives up on a running capture. */
export const MAX_FAILURES = 3;
/** After "Repair hub setup" the hub restarts: how often to ask whether it is back, and for how long. */
export const REPAIR_POLL_MS = 10000;
export const REPAIR_MAX_POLLS = 36;

export function createDiagnosticsController({
  api,
  pausePolling,
  resumePolling,
  setTimer = (fn, ms) => setTimeout(fn, ms),
  clearTimer = (id) => clearTimeout(id),
  now = () => new Date(),
  confirmSendHubAccount = null,
  onChange = () => {},
}) {
  /* snapshot: undefined until the first read, null when it failed.
     busy: "", "loading", "starting", "stopping", "repairing", "sending-account"
     or "downloading". accountResult holds the explicit send's inline result.
     repaired (#278): null, or what "Repair hub setup" did and where the hub's
     restart is: phase "restarting" (asking every REPAIR_POLL_MS), "back" (the
     hub answered again, with the setup read afresh) or "late" (it did not
     answer in time). */
  const state = { snapshot: undefined, error: "", busy: "", failures: 0, repaired: null, accountResult: null };
  let timer = null;
  let restartTimer = null;
  let held = false;
  let disposed = false;
  let generation = 0;

  const emit = () => { if (!disposed) onChange(state); };
  const running = () => state.snapshot?.capture?.state === "running";

  function hold() {
    if (held) return;
    held = true;
    pausePolling(HOLD_REASON);
  }

  function release() {
    if (!held) return;
    held = false;
    resumePolling(HOLD_REASON);
  }

  function cancelTimer() {
    if (timer !== null) clearTimer(timer);
    timer = null;
  }

  function cancelRestartTimer() {
    if (restartTimer !== null) clearTimer(restartTimer);
    restartTimer = null;
  }

  /* Poll again while the capture runs; let the page's polling go when it is over. */
  function schedule() {
    cancelTimer();
    const delay = diagnosticsPollDelay(state.snapshot);
    if (delay === null || disposed) {
      release();
      return;
    }
    hold();
    timer = setTimer(poll, delay);
  }

  async function poll() {
    timer = null;
    if (disposed) return;
    const mine = generation;
    try {
      const snapshot = await api.getRemoteDiagnostics();
      if (mine !== generation || disposed) return;
      /* The hub skips the radio while a capture runs: keep the slot table already read. */
      state.snapshot = withRemotes(snapshot, state.snapshot);
      state.failures = 0;
      state.error = "";
    } catch (error) {
      if (mine !== generation || disposed) return;
      state.failures += 1;
      if (state.failures >= MAX_FAILURES) {
        state.error = "The page lost contact with the hub while the check was running. The hub ends the check by itself after five minutes.";
        release();
        emit();
        return;
      }
    }
    emit();
    schedule();
  }

  function withRemotes(next, previous) {
    const remotes = next?.checks?.remotes;
    const before = previous?.checks?.remotes;
    if (remotes?.skipped && before && !before.skipped && next.checks) {
      return { ...next, checks: { ...next.checks, remotes: before } };
    }
    return next;
  }

  async function load() {
    const mine = ++generation;
    /* A read the person asked for after the repair: the notice has been seen. */
    if (state.repaired && state.repaired.phase !== "restarting") state.repaired = null;
    state.busy = "loading";
    state.error = "";
    emit();
    try {
      const snapshot = await api.getRemoteDiagnostics();
      if (mine !== generation || disposed) return;
      state.snapshot = withRemotes(snapshot, state.snapshot);
      state.failures = 0;
    } catch (error) {
      if (mine !== generation || disposed) return;
      /* An older hub has no diagnostics route. */
      state.snapshot = error?.status === 404 ? false : null;
      state.error = error?.status === 404 ? "" : (error?.message || "The hub didn't answer.");
    }
    state.busy = "";
    emit();
    schedule();
  }

  /* `restart` ends a running capture cleanly and starts a new one. */
  async function start({ restart = false } = {}) {
    if (state.busy === "starting" || state.busy === "stopping") return;
    const mine = ++generation;
    cancelTimer();
    state.busy = "starting";
    state.error = "";
    emit();
    /* Before the hub follows its log: nothing of ours should land in it. */
    hold();
    try {
      const snapshot = await api.setRemoteDiagnostics("start", { restart });
      if (mine !== generation || disposed) return;
      state.snapshot = withRemotes(snapshot, state.snapshot);
      state.failures = 0;
    } catch (error) {
      if (mine !== generation || disposed) return;
      state.error = error?.message || "The hub couldn't start the check.";
    }
    state.busy = "";
    emit();
    schedule();
  }

  async function stop() {
    if (state.busy === "starting" || state.busy === "stopping") return;
    const mine = ++generation;
    cancelTimer();
    state.busy = "stopping";
    state.error = "";
    emit();
    try {
      const snapshot = await api.setRemoteDiagnostics("stop");
      if (mine !== generation || disposed) return;
      state.snapshot = withRemotes(snapshot, state.snapshot);
      state.failures = 0;
    } catch (error) {
      if (mine !== generation || disposed) return;
      state.error = error?.message || "The hub couldn't stop the check.";
    }
    state.busy = "";
    emit();
    /* A stop that failed leaves the capture running: keep reading it. */
    schedule();
  }

  /* #278: ask the hub to repair its setup (mode 2 to 3) and restart. The page
     has already shown the person what it does and asked. Afterwards the hub
     is down for a while: read it every REPAIR_POLL_MS until it answers again
     having restarted (it was seen down, or its uptime went backwards), then
     show the setup it holds now. */
  async function repair() {
    if (state.busy && state.busy !== "loading") return;
    if (running()) return;
    const mine = ++generation;
    cancelTimer();
    cancelRestartTimer();
    state.busy = "repairing";
    state.error = "";
    state.repaired = null;
    emit();
    const before = state.snapshot?.hub?.uptimeSeconds;
    let reply;
    try {
      reply = await api.repairHubSetup();
    } catch (error) {
      if (mine !== generation || disposed) return;
      state.busy = "";
      state.error = error?.message || "The hub couldn't repair its setup.";
      emit();
      return;
    }
    if (mine !== generation || disposed) return;
    state.busy = "";
    state.repaired = {
      phase: "restarting",
      backup: String(reply?.backup || ""),
      message: String(reply?.message || ""),
      doctor: reply?.doctor === true,
      polls: 0,
      sawDown: false,
      uptimeBefore: typeof before === "number" && before >= 0 ? before : null,
    };
    emit();
    waitForRestart();
  }

  function waitForRestart() {
    cancelRestartTimer();
    if (disposed || state.repaired?.phase !== "restarting") return;
    restartTimer = setTimer(checkRestart, REPAIR_POLL_MS);
  }

  async function checkRestart() {
    restartTimer = null;
    const repaired = state.repaired;
    if (disposed || repaired?.phase !== "restarting") return;
    repaired.polls += 1;
    try {
      const snapshot = await api.getRemoteDiagnostics();
      if (disposed || state.repaired !== repaired) return;
      const uptime = snapshot?.hub?.uptimeSeconds;
      const restarted = repaired.sawDown ||
        (typeof uptime === "number" && uptime >= 0 && repaired.uptimeBefore !== null && uptime < repaired.uptimeBefore);
      if (restarted) {
        state.snapshot = withRemotes(snapshot, state.snapshot);
        state.failures = 0;
        repaired.phase = "back";
        emit();
        schedule();
        return;
      }
    } catch (error) {
      if (disposed || state.repaired !== repaired) return;
      repaired.sawDown = true;
    }
    if (repaired.polls >= REPAIR_MAX_POLLS) repaired.phase = "late";
    emit();
    waitForRestart();
  }

  /* The only path that sends account data. The view supplies the warning and
     asks once; nothing here runs at boot, after a sync or after a notify. */
  async function sendHubAccount(slot) {
    const chosen = Number(slot);
    if (state.busy && state.busy !== "loading") return;
    if (!Number.isInteger(chosen) || chosen < 1 || chosen > 6) {
      state.accountResult = { ok: false, slot: chosen, message: "Choose a paired screen remote's slot, 1 to 6. Nothing was sent." };
      emit();
      return;
    }
    if (running()) {
      state.accountResult = { ok: false, slot: chosen, message: "Stop the remote setup capture before sending the hub account. Nothing was sent." };
      emit();
      return;
    }
    if (typeof confirmSendHubAccount !== "function") {
      state.accountResult = { ok: false, slot: chosen, message: "Explicit confirmation is required before the hub account can be sent." };
      emit();
      return;
    }
    const mine = ++generation;
    cancelTimer();
    state.busy = "sending-account";
    state.accountResult = null;
    emit();
    try {
      const confirmed = await confirmSendHubAccount(chosen);
      if (mine !== generation || disposed) return;
      if (!confirmed) {
        state.accountResult = null;
      } else if (running()) {
        state.accountResult = { ok: false, slot: chosen, message: "The remote setup capture started before the send. Stop it and try again; nothing was sent." };
      } else {
        const reply = await api.sendHubAccount({ slot: chosen, confirm: true });
        if (mine !== generation || disposed) return;
        if (reply?.sent !== true) throw new Error(reply?.error || reply?.message || "The hub could not confirm the account send.");
        state.accountResult = {
          ok: true,
          slot: chosen,
          message: String(reply?.message || "The hub account was sent. If the conflict remains, restart the remote."),
        };
      }
    } catch (error) {
      if (mine !== generation || disposed) return;
      state.accountResult = {
        ok: false,
        slot: chosen,
        message: error?.message || "The hub couldn't send the account. Nothing was confirmed as sent.",
      };
    }
    if (mine !== generation || disposed) return;
    state.busy = "";
    emit();
    schedule();
  }

  /* The file to attach: a fresh read with the captured lines. */
  async function report() {
    if (state.busy === "downloading") return null;
    state.busy = "downloading";
    state.error = "";
    emit();
    try {
      const snapshot = await api.getRemoteDiagnostics({ lines: true });
      return buildDiagnosticsReport(withRemotes(snapshot, state.snapshot), { now: now() });
    } catch (error) {
      state.error = error?.message || "The hub didn't send the diagnostics.";
      return null;
    } finally {
      state.busy = "";
      emit();
    }
  }

  function dispose() {
    disposed = true;
    generation += 1;
    cancelTimer();
    cancelRestartTimer();
    release();
  }

  return { state, load, start, stop, repair, sendHubAccount, report, dispose, running, pollMs: DIAGNOSTICS_POLL_MS };
}
