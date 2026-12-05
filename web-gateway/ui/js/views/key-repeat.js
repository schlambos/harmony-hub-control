/* Hold-to-repeat through the web gateway, served at js/views/key-repeat.js
   in place of the hub version (tools/webui-sim/public/js/views/key-repeat.js,
   served unchanged as key-repeat.hub.js; its key list and limits are
   re-exported from there).

   Same interface: startRepeat(send, { onEnd, timers, holdId }) returns
   stop(); send(status, holdId) is remote-pad.js's call to api.irSend.
   remote-pad.js calls startRepeat on pointerdown, so a quick tap and the
   start of a long hold look the same at first. A gesture therefore runs in
   phases, and only a key that is still held after REPEAT_AFTER_MS becomes a
   hold on the gateway:

   1. tap        at once, send("press"): ONE discrete command (command.send,
                 one pressrelease). Nothing waits for a timer or for the
                 pointerup, and a quick tap sends nothing else.
   2. threshold  REPEAT_AFTER_MS (380 ms) after the gesture started, not
                 after the tap's answer. If the key is still held and the tap
                 has been answered with success, the gesture is promoted.
                 If the tap is still unanswered then, nothing more is sent
                 yet; its later success promotes the gesture only if the key
                 is still held at that moment.
   3. promotion  once, send("hold"): hold.start. The hold's own press is the
                 first intentional repeat; no further discrete tap is sent.
   4. holding    after hold.start's answer, send("hold") renews the lease at
                 the gateway's negotiated holdRenewEveryMs, one at a time; the
                 gateway, not the page, paces the hub's heartbeats.
   5. stop()     send("release") at once, also while hold.start is still
                 unanswered (the gateway then cancels a press that hasn't
                 gone out, or releases after it); api.js sends hold.release
                 only for a gesture whose hold.start was issued, so letting go
                 of a tap sends nothing.

   Every end of a gesture (let go, slid off, a refused or unknown tap, a
   refused hold.start, the gateway's hold.ended, a dropped connection,
   releaseAllHolds on a view change, a hidden or closed page or a catalog
   change) goes through stop(): it marks the gesture stopped and clears its
   timers in the same task, so no timer and no late answer can promote it
   afterwards. Nothing is retried or replayed. */

import { MAX_REPEAT_MS, REPEATABLE_KEYS, HEARTBEAT_MS, newHoldId } from "./key-repeat.hub.js";
import { gateway } from "../gateway/runtime.js";

export { MAX_REPEAT_MS, REPEATABLE_KEYS, HEARTBEAT_MS, newHoldId };

/** How long a repeat key must stay held, from the pointerdown, before it repeats. Shorter is a tap. */
export const REPEAT_AFTER_MS = 380;

/** Renewals that fail in a row (other than "hold not active") before the hold is given up. */
const MAX_FAILED_RENEWALS = 3;

const ENDED_TEXT = {
  lease_expired: "the gateway let go (no renewal in time)",
  max_duration: "stopped after the longest hold",
  engine_error: "the hub refused the repeat",
  hub_disconnected: "the hub connection dropped",
  slow_client: "the connection was too slow",
  shutdown: "the gateway is shutting down",
  client_gone: "the connection dropped",
};

const running = new Map(); // holdId -> { end(error, reason), stop(), promoted() }

/** Let go of every running gesture now (view change, hidden or closed page, catalog change). */
export function releaseAllHolds() {
  for (const hold of [...running.values()]) hold.stop();
}

/** Gestures still running (taps not yet let go included). */
export function activeHoldCount() {
  return running.size;
}

gateway.subscribe((event) => {
  if (event.type === "hold.ended") {
    const hold = running.get(event.frame?.holdId);
    if (!hold) return;
    const reason = event.frame.reason;
    if (reason === "released") hold.stop();
    else if (reason === "superseded") hold.end(null, "superseded");
    else hold.end(new Error(ENDED_TEXT[reason] ?? "the hold ended"), "ended");
  } else if (event.type === "disconnected") {
    for (const hold of [...running.values()]) {
      // A tap without a hold has nothing for the gateway to let go of: it
      // just ends (an unanswered tap reports its own lost answer).
      if (hold.promoted()) hold.end(new Error("the connection to the gateway dropped; the gateway lets go by itself"), "ended");
      else hold.stop();
    }
  }
});

export function startRepeat(send, { onEnd, timers = globalThis, holdId = newHoldId() } = {}) {
  let phase = "tap"; // "tap" -> "promoting" -> "holding"; "stopped" at the end
  let tapAnswered = false; // the discrete command succeeded
  let thresholdPassed = false;
  let ended = false;
  let renewing = false;
  let failedRenewals = 0;
  let threshold = null;
  let interval = null;
  let backstop = null;
  let tapped = null;
  let stopping = null;

  const stopped = () => phase === "stopped";
  const renewEvery = Math.max(50, Number(gateway.limits?.holdRenewEveryMs) || HEARTBEAT_MS);
  const capMs = (Number(gateway.limits?.holdMaxMs) || MAX_REPEAT_MS) + 1000;

  const end = (error, reason) => {
    if (ended) return;
    ended = true;
    onEnd?.(error, reason);
    stop();
  };

  const renew = () => {
    if (phase !== "holding" || renewing) return;
    renewing = true;
    Promise.resolve()
      .then(() => send("hold", holdId))
      .then(
        () => {
          failedRenewals = 0;
        },
        (error) => {
          if (stopped()) return;
          const code = error?.data?.code;
          if (code === "hold_not_active") end(error, "ended");
          else if (code === "offline" || code === "connection_lost") end(error, "ended");
          else if (++failedRenewals >= MAX_FAILED_RENEWALS) end(error, "failed");
        },
      )
      .finally(() => {
        renewing = false;
      });
  };

  // Promote at most once, and only while the same gesture is still held,
  // its tap succeeded and the threshold has passed (in either order).
  const promote = () => {
    if (phase !== "tap" || !tapAnswered || !thresholdPassed) return;
    phase = "promoting";
    Promise.resolve()
      .then(() => (stopped() ? null : send("hold", holdId)))
      .then(
        () => {
          if (stopped()) return;
          phase = "holding";
          renew();
          interval = timers.setInterval(renew, renewEvery);
        },
        (error) => {
          // Let go before the hold's press went out: nothing was sent, and
          // the gateway said so. Not a failure of the key.
          if (stopped() && error?.data?.code === "cancelled") end(error, "ended");
          else end(error, "failed");
        },
      );
  };

  running.set(holdId, { end, stop: () => stop(), promoted: () => phase === "promoting" || phase === "holding" });
  backstop = timers.setTimeout(() => end(null, "cap"), capMs);
  threshold = timers.setTimeout(() => {
    threshold = null;
    thresholdPassed = true;
    promote();
  }, REPEAT_AFTER_MS);

  tapped = Promise.resolve()
    .then(() => send("press", holdId))
    .then(
      () => {
        tapAnswered = true;
        promote();
      },
      // Refused, or its outcome unknown: the gesture ends here and is never promoted.
      (error) => end(error, "failed"),
    );

  function stop() {
    if (stopping) return stopping;
    phase = "stopped";
    running.delete(holdId);
    timers.clearTimeout(threshold);
    if (interval !== null) timers.clearInterval(interval);
    timers.clearTimeout(backstop);
    threshold = null;
    interval = null;
    // The release is handed over now, with the same holdId, whether or not
    // hold.start has been answered; api.js sends it only for a hold that was
    // started. The returned promise also waits for the tap's own answer (as
    // the hub version's does), so the caller's status line shows its result.
    const released = Promise.resolve()
      .then(() => send("release", holdId))
      .catch(() => {});
    stopping = Promise.all([released, tapped]).then(() => {});
    return stopping;
  }

  return stop;
}
