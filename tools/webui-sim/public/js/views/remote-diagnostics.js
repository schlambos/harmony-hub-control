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

export function createDiagnosticsController({
  api,
  pausePolling,
  resumePolling,
  setTimer = (fn, ms) => setTimeout(fn, ms),
  clearTimer = (id) => clearTimeout(id),
  now = () => new Date(),
  onChange = () => {},
}) {
  /* snapshot: undefined until the first read, null when it failed.
     busy: "", "loading", "starting", "stopping" or "downloading". */
  const state = { snapshot: undefined, error: "", busy: "", failures: 0 };
  let timer = null;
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
    release();
  }

  return { state, load, start, stop, report, dispose, running, pollMs: DIAGNOSTICS_POLL_MS };
}
