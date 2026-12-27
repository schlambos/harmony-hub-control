/* The browser's one connection to the web gateway (/ws, protocol 1;
   web-gateway/ARCHITECTURE.md "Browser contract").

   One WebSocket per page, whatever view is on screen. The gateway's hello
   carries the full snapshot (state and catalog); state, catalog and
   hold.ended events follow on the same socket, in order. Requests carry
   unique IDs and are answered by an ack with the same ID.

   Nothing is queued or replayed: a request made while the socket is down
   fails at once ("offline", not sent); a request whose answer is lost with
   the socket fails as "connection_lost" with outcome "unknown" (it may
   have run). The page never retries an actuation by itself.

   Freshness: `live` is true only between a hello (or a successful resume
   probe) and the next sign of trouble. After a reconnect, a gateway
   restart or a return from the background the model is resynchronised
   from the next hello before it counts as live again. `live` says the
   gateway socket carries a current snapshot; whether the hub's own state
   is current is the snapshot's business (state.js, activity.fresh).

   Admission: requests waiting for their ack are counted per class, and
   each class has its own bound, so a busy class can't starve another:
   - control: command.send, hold.start and activity starts share the
     gateway's maxInflight (a PowerOff waiting takes one of those slots
     too, as it does on the gateway);
   - poweroff: activity.start "-1" has its own reserved slot (one at a
     time; the gateway refuses a second as already_in_progress anyway),
     so PowerOff still goes out while ordinary commands fill maxInflight;
   - release: hold.release has its own bound, so a release is never held
     back by ordinary commands or reads;
   - other: renewals and gateway-local reads.
   None of these queue: a request over its bound is refused at once as
   not sent. */

const MAX_OTHER_PENDING = 32; // renewals and reads: small and answered at once
const MAX_RELEASE_PENDING = 16; // releases, apart from everything else
const MAX_POWEROFF_PENDING = 1; // the reserved PowerOff slot
const CONTROL_ACK_TIMEOUT_MS = 70000; // an activity start may take the engine 60 s to accept
const OTHER_ACK_TIMEOUT_MS = 5000;
const PROBE_TIMEOUT_MS = 3000;
const IDLE_PROBE_MS = 25000; // a gateway-local state.get while visible and quiet: finds half-open sockets
const LONG_HIDDEN_MS = 5000; // hidden longer than this: reconnect instead of probing
const BACKOFF_MIN_MS = 500;
const BACKOFF_MAX_MS = 10000;

export const CONTROL_OPS = new Set(["command.send", "hold.start", "activity.start"]);

/** PowerOff: the activity start that turns everything off. */
export function isPowerOff(op, args) {
  return op === "activity.start" && String(args?.activityId) === "-1";
}

/** The admission class of a request (see the header). */
export function admissionClass(op, args) {
  if (isPowerOff(op, args)) return "poweroff";
  if (op === "hold.release") return "release";
  return CONTROL_OPS.has(op) ? "control" : "other";
}

/** The gateway's refusal or a transport failure, with the ack's error fields. */
export class GatewayError extends Error {
  constructor(code, message, fields = {}) {
    super(message);
    this.name = "GatewayError";
    this.code = code;
    this.fields = fields;
    this.outcome = fields.outcome ?? null;
  }
}

function randomToken() {
  const bytes = new Uint8Array(6);
  globalThis.crypto.getRandomValues(bytes);
  return Array.from(bytes, (b) => b.toString(36).padStart(2, "0")).join("");
}

export function createGatewayClient({
  url = () => `${location.protocol === "https:" ? "wss:" : "ws:"}//${location.host}/ws`,
  WebSocketImpl = globalThis.WebSocket,
  timers = globalThis,
  now = () => Date.now(),
  random = Math.random,
  doc = globalThis.document,
  win = globalThis,
} = {}) {
  const listeners = new Set();
  const pending = new Map(); // id -> { op, resolve, reject, timer, socket }
  const nonce = randomToken();
  let counter = 0;
  let socket = null;
  let generation = 0;
  let attempt = 0;
  let reconnectTimer = null;
  let idleTimer = null;
  let hiddenSince = null;
  let probing = null;
  let stopped = false;
  let limits = null;

  const status = {
    connection: "connecting", // connecting · open · offline
    live: false, // a snapshot from this socket has been applied and nothing since said otherwise
    clientId: null,
    gateway: null,
    since: now(),
  };

  function notify(event) {
    for (const fn of listeners) fn(event);
  }

  function setStatus(changes) {
    Object.assign(status, changes);
    notify({ type: "status", status });
  }

  function failPending(match, makeError) {
    for (const [id, entry] of [...pending]) {
      if (!match(entry)) continue;
      pending.delete(id);
      timers.clearTimeout(entry.timer);
      entry.reject(makeError(entry));
    }
  }

  function lost(entry) {
    // The frame went out on a socket that is gone: it may have run.
    return new GatewayError("connection_lost", "the connection to the gateway dropped before it answered", {
      outcome: CONTROL_OPS.has(entry.op) || entry.op === "hold.release" ? "unknown" : null,
    });
  }

  function scheduleIdleProbe() {
    timers.clearTimeout(idleTimer);
    idleTimer = timers.setTimeout(() => {
      if (!doc || !doc.hidden) probe();
      else scheduleIdleProbe();
    }, IDLE_PROBE_MS);
  }

  function open() {
    if (stopped) return;
    timers.clearTimeout(reconnectTimer);
    reconnectTimer = null;
    const mine = ++generation;
    let ws;
    try {
      ws = new WebSocketImpl(url());
    } catch (_) {
      scheduleReconnect();
      return;
    }
    socket = ws;
    setStatus({ connection: "connecting", live: false });
    ws.onmessage = (message) => {
      if (mine !== generation) return; // a late frame of a socket already replaced
      let frame;
      try {
        frame = JSON.parse(message.data);
      } catch (_) {
        return;
      }
      scheduleIdleProbe();
      handle(frame);
    };
    ws.onopen = () => {
      if (mine !== generation) return;
      setStatus({ connection: "open" });
    };
    ws.onclose = () => {
      if (mine !== generation) return;
      dropped();
    };
    ws.onerror = () => {};
  }

  function dropped() {
    const old = socket;
    socket = null;
    generation += 1;
    timers.clearTimeout(idleTimer);
    failPending((entry) => entry.socket === old, lost);
    setStatus({ connection: "offline", live: false, since: now() });
    notify({ type: "disconnected" });
    scheduleReconnect();
  }

  function scheduleReconnect() {
    if (stopped || reconnectTimer) return;
    const base = Math.min(BACKOFF_MAX_MS, BACKOFF_MIN_MS * 2 ** Math.min(attempt, 10));
    attempt += 1;
    reconnectTimer = timers.setTimeout(() => {
      reconnectTimer = null;
      open();
    }, base * (0.8 + 0.2 * random()));
  }

  /** Close the current socket (if any) and connect again now. */
  function reconnectNow() {
    if (stopped) return;
    attempt = 0;
    timers.clearTimeout(reconnectTimer);
    reconnectTimer = null;
    if (socket) {
      const old = socket;
      try {
        old.close(4000, "reconnect");
      } catch (_) {}
      dropped();
      timers.clearTimeout(reconnectTimer);
      reconnectTimer = null;
    }
    open();
  }

  function handle(frame) {
    if (!frame || typeof frame !== "object") return;
    if (frame.type === "ack") {
      const entry = pending.get(frame.id);
      if (!entry) return;
      pending.delete(frame.id);
      timers.clearTimeout(entry.timer);
      if (frame.ok) entry.resolve(frame.result ?? {});
      else {
        const error = frame.error ?? {};
        entry.reject(new GatewayError(String(error.code ?? "error"), String(error.message ?? "the gateway refused"), error));
      }
      return;
    }
    if (frame.type === "hello") {
      attempt = 0;
      limits = frame.limits ?? null;
      notify({ type: "hello", frame });
      setStatus({ connection: "open", live: true, clientId: frame.clientId ?? null, gateway: frame.gateway ?? null });
      return;
    }
    if (frame.type === "state" || frame.type === "catalog" || frame.type === "haState" || frame.type === "hold.ended") {
      notify({ type: frame.type, frame });
    }
  }

  function waitingIn(...classes) {
    let n = 0;
    for (const entry of pending.values()) if (classes.includes(entry.cls)) n += 1;
    return n;
  }

  /* Why a request of this class can't be sent now (its bound is full), or null. */
  function admissionRefusal(cls) {
    if (cls === "poweroff") {
      // Only its reserved slot counts: ordinary commands never hold PowerOff back.
      if (waitingIn("poweroff") < MAX_POWEROFF_PENDING) return null;
      return new GatewayError("already_in_progress", "everything is already being turned off", {
        reason: "power_off_pending", outcome: "not_sent",
      });
    }
    let waiting;
    let cap;
    if (cls === "control") {
      // The gateway counts a waiting PowerOff against this browser's maxInflight too.
      waiting = waitingIn("control", "poweroff");
      cap = Math.max(1, Number(limits?.maxInflight) || 4);
    } else if (cls === "release") {
      waiting = waitingIn("release");
      cap = MAX_RELEASE_PENDING;
    } else {
      waiting = waitingIn("other");
      cap = MAX_OTHER_PENDING;
    }
    if (waiting < cap) return null;
    return new GatewayError("busy", "too many commands are waiting for the gateway", {
      reason: "client_limit", outcome: "not_sent",
    });
  }

  /**
   * Send one operation. Rejects at once, without sending, when the socket is
   * not open or too many requests wait; never queues.
   */
  function request(op, args = {}, { timeoutMs } = {}) {
    return new Promise((resolve, reject) => {
      if (!socket || socket.readyState !== 1 || !status.live) {
        reject(new GatewayError("offline", "not connected to the gateway", { outcome: "not_sent" }));
        return;
      }
      const cls = admissionClass(op, args);
      const control = CONTROL_OPS.has(op); // PowerOff included: an actuation with the long ack timeout
      const refusal = admissionRefusal(cls);
      if (refusal) {
        reject(refusal);
        return;
      }
      counter += 1;
      const id = `b${nonce}-${counter}`;
      const ms = timeoutMs ?? (control ? CONTROL_ACK_TIMEOUT_MS : OTHER_ACK_TIMEOUT_MS);
      const entry = { op, cls, resolve, reject, socket, timer: null };
      entry.timer = timers.setTimeout(() => {
        if (pending.get(id) !== entry) return;
        pending.delete(id);
        reject(new GatewayError("timeout", "the gateway didn't answer in time", {
          outcome: control || op === "hold.release" ? "unknown" : null,
        }));
      }, ms);
      pending.set(id, entry);
      try {
        socket.send(JSON.stringify({ id, op, ...args }));
      } catch (_) {
        pending.delete(id);
        timers.clearTimeout(entry.timer);
        reject(new GatewayError("offline", "not connected to the gateway", { outcome: "not_sent" }));
      }
    });
  }

  /* A gateway-local read that proves the socket still carries traffic (an
     iOS page back from suspension may hold a dead socket that never
     closes). No hub request: the gateway answers from memory. */
  function probe({ stale = false } = {}) {
    if (probing) return probing;
    if (!socket || socket.readyState !== 1) {
      reconnectNow();
      return Promise.resolve();
    }
    const mine = generation;
    // Back from the background: what is on screen is unconfirmed until the
    // gateway answers. A quiet-socket check keeps the page live meanwhile.
    if (stale && status.live) setStatus({ live: false });
    probing = rawProbe().then((result) => {
      probing = null;
      if (mine !== generation) return;
      if (result?.state) {
        notify({ type: "state", frame: { type: "state", state: result.state } });
        setStatus({ live: true });
        scheduleIdleProbe();
      } else {
        reconnectNow();
      }
    });
    return probing;
  }

  function rawProbe() {
    return new Promise((resolve) => {
      counter += 1;
      const id = `b${nonce}-${counter}`;
      const entry = { op: "state.get", cls: "other", resolve, reject: () => resolve(null), socket, timer: null };
      entry.timer = timers.setTimeout(() => {
        pending.delete(id);
        resolve(null);
      }, PROBE_TIMEOUT_MS);
      pending.set(id, entry);
      try {
        socket.send(JSON.stringify({ id, op: "state.get" }));
      } catch (_) {
        pending.delete(id);
        timers.clearTimeout(entry.timer);
        resolve(null);
      }
    });
  }

  function onVisibility() {
    if (!doc) return;
    if (doc.hidden) {
      hiddenSince = now();
      return;
    }
    const away = hiddenSince === null ? 0 : now() - hiddenSince;
    hiddenSince = null;
    if (!socket || away > LONG_HIDDEN_MS) reconnectNow();
    else probe({ stale: true });
  }

  function onPageShow(event) {
    // Back from the back/forward cache: the socket was closed when the page was frozen.
    if (event?.persisted) reconnectNow();
  }

  function onOnline() {
    if (!status.live) reconnectNow();
  }

  function start() {
    stopped = false;
    doc?.addEventListener?.("visibilitychange", onVisibility);
    win?.addEventListener?.("pageshow", onPageShow);
    win?.addEventListener?.("online", onOnline);
    open();
  }

  function stop() {
    stopped = true;
    timers.clearTimeout(reconnectTimer);
    timers.clearTimeout(idleTimer);
    doc?.removeEventListener?.("visibilitychange", onVisibility);
    win?.removeEventListener?.("pageshow", onPageShow);
    win?.removeEventListener?.("online", onOnline);
    const old = socket;
    socket = null;
    generation += 1;
    failPending(() => true, lost);
    try {
      old?.close(1000, "page closed");
    } catch (_) {}
  }

  return {
    status,
    get limits() {
      return limits;
    },
    get pendingCount() {
      return pending.size;
    },
    start,
    stop,
    request,
    probe,
    reconnectNow,
    /** Send a frame without waiting for its ack (a release on pagehide). */
    fire(op, args = {}) {
      if (!socket || socket.readyState !== 1) return false;
      counter += 1;
      try {
        socket.send(JSON.stringify({ id: `b${nonce}-${counter}`, op, ...args }));
        return true;
      } catch (_) {
        return false;
      }
    },
    subscribe(fn) {
      listeners.add(fn);
      return () => listeners.delete(fn);
    },
  };
}
