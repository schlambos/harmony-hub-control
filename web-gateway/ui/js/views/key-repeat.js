/* Hold-to-repeat through the web gateway, served at js/views/key-repeat.js
   in place of the hub version (tools/webui-sim/public/js/views/key-repeat.js,
   served unchanged as key-repeat.hub.js; its key list and limits are
   re-exported from there).

   Same interface: startRepeat(send, { onEnd, timers, holdId }) returns
   stop(); send(status, holdId) is remote-pad.js's call to api.irSend, which
   maps "press" / "hold" / "release" to hold.start / hold.renew /
   hold.release. What differs from the hub version:

   - renewals follow the gateway's negotiated holdRenewEveryMs, one at a
     time; the gateway, not the page, paces the hub's heartbeats;
   - stop() sends the release at once with the same holdId, also while the
     hold.start is still unanswered (the gateway then cancels a press that
     hasn't gone out, or releases after it); it never waits for an answer;
   - the gateway's hold.ended event ends the hold here too;
   - every running hold is listed, so the shell can let go of all of them
     when the view changes, the page is hidden or closed, or the catalog
     changes (releaseAllHolds). */

import { MAX_REPEAT_MS, REPEATABLE_KEYS, HEARTBEAT_MS, newHoldId } from "./key-repeat.hub.js";
import { gateway } from "../gateway/runtime.js";

export { MAX_REPEAT_MS, REPEATABLE_KEYS, HEARTBEAT_MS, newHoldId };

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

const running = new Map(); // holdId -> { end(error, reason), stop() }

/** Let go of every running hold now (view change, hidden or closed page, catalog change). */
export function releaseAllHolds() {
  for (const hold of [...running.values()]) hold.stop();
}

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
      hold.end(new Error("the connection to the gateway dropped; the gateway lets go by itself"), "ended");
    }
  }
});

export function startRepeat(send, { onEnd, timers = globalThis, holdId = newHoldId() } = {}) {
  let stopped = false;
  let ended = false;
  let renewing = false;
  let failedRenewals = 0;
  let interval = null;
  let backstop = null;
  let stopping = null;
  let pressRefused = false; // refused before it was sent: there is nothing to release

  const renewEvery = Math.max(50, Number(gateway.limits?.holdRenewEveryMs) || HEARTBEAT_MS);
  const capMs = (Number(gateway.limits?.holdMaxMs) || MAX_REPEAT_MS) + 1000;

  const end = (error, reason) => {
    if (ended) return;
    ended = true;
    onEnd?.(error, reason);
    stop();
  };

  const renew = () => {
    if (stopped || renewing) return;
    renewing = true;
    Promise.resolve()
      .then(() => send("hold", holdId))
      .then(
        () => {
          failedRenewals = 0;
        },
        (error) => {
          if (stopped) return;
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

  const hold = { end, stop: () => stop() };
  running.set(holdId, hold);
  backstop = timers.setTimeout(() => end(null, "cap"), capMs);

  Promise.resolve()
    .then(() => send("press", holdId))
    .then(
      () => {
        if (stopped) return;
        renew();
        interval = timers.setInterval(renew, renewEvery);
      },
      (error) => {
        const code = error?.data?.code;
        const unknown = error?.data?.outcome === "unknown" || code === "timeout";
        if (!unknown && !stopping) pressRefused = true;
        // Let go before the press went out: nothing was sent, and the
        // gateway said so. Not a failure of the key.
        if (stopped && code === "cancelled") end(error, "ended");
        else end(error, "failed");
      },
    );

  function stop() {
    if (stopping) return stopping;
    stopped = true;
    running.delete(holdId);
    if (interval !== null) timers.clearInterval(interval);
    timers.clearTimeout(backstop);
    // The release goes out now, with the same holdId, whether or not the
    // start has been answered; its own answer isn't awaited by anyone.
    stopping = pressRefused
      ? Promise.resolve()
      : Promise.resolve()
        .then(() => send("release", holdId))
        .catch(() => {});
    return stopping;
  }

  return stop;
}
