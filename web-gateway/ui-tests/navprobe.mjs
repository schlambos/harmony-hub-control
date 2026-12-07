// Cold and warm navigation timing for the gateway UI and the original web
// app (development only). The same probe and the same scripted steps run
// against both, so their samples can be compared one to one.
//
// The probe is an init script: it runs in the page before the app and only
// observes. It records, per step,
//   input        the pointerdown's event timestamp (real input from the
//                browser's input pipeline, not a synthetic click());
//   route        the app's own hashchange handler, from its start until it
//                and the route it started have finished (the app's route()
//                is async when the view it leaves can ask to stay);
//   observers    time spent in MutationObserver callbacks and in
//                queueMicrotask callbacks during the step (the gateway's
//                adapters and anything else in the page);
//   frame        the first requestAnimationFrame callback after the route,
//                and the first task after that frame (setTimeout 0 from the
//                rAF callback, as the app's own melodious:view measure);
//   eventTiming  the browser's Event Timing entries (input to next paint,
//                as the engine itself measures it), where supported;
//   loaf         Long Animation Frame entries with script attribution
//                (Chromium only).
// requestAnimationFrame is a scheduling observation: it says the engine
// began a frame, not that pixels reached a display.

export const PHONE = { width: 390, height: 844 };

/** The init script. Serialized by Playwright; keep it self-contained. */
export function navProbe() {
  const now = () => performance.now();
  const P = {
    steps: [], cur: null, usableAt: null, usableFrameAt: null,
    observers: { count: 0, ms: 0 }, microtasks: { count: 0, ms: 0 },
    ws: { createdAt: null, openAt: null, firstMessageAt: null },
    events: [], loaf: [], longtasks: [], paint: [],
  };
  window.__nav = P;
  const charge = (kind, ms) => {
    P[kind].count += 1;
    P[kind].ms += ms;
    if (P.cur) {
      P.cur[`${kind}Count`] += 1;
      P.cur[`${kind}Ms`] += ms;
    }
  };

  const NativeObserver = window.MutationObserver;
  window.MutationObserver = class extends NativeObserver {
    constructor(callback) {
      super(function (records, observer) {
        const t = now();
        try {
          return callback.call(this, records, observer);
        } finally {
          charge("observers", now() - t);
        }
      });
    }
  };
  const nativeMicrotask = window.queueMicrotask.bind(window);
  window.queueMicrotask = (callback) => nativeMicrotask(() => {
    const t = now();
    try {
      callback();
    } finally {
      charge("microtasks", now() - t);
    }
  });

  const NativeSocket = window.WebSocket;
  window.WebSocket = class extends NativeSocket {
    constructor(...args) {
      super(...args);
      if (P.ws.createdAt == null) {
        P.ws.createdAt = now();
        this.addEventListener("open", () => { P.ws.openAt ??= now(); });
        this.addEventListener("message", () => { P.ws.firstMessageAt ??= now(); });
      }
    }
  };

  // The frame after a route: rAF, then the first task after it.
  const afterRoute = (step) => {
    step.routeEnd = now();
    requestAnimationFrame(() => {
      step.frameAt ??= now();
      setTimeout(() => { step.afterFrameAt ??= now(); }, 0);
    });
  };
  const wrapped = new WeakMap();
  const nativeAdd = EventTarget.prototype.addEventListener;
  const nativeRemove = EventTarget.prototype.removeEventListener;
  EventTarget.prototype.addEventListener = function (type, listener, options) {
    if (this === window && type === "hashchange" && typeof listener === "function") {
      const wrap = function (event) {
        const step = P.cur;
        const t0 = now();
        if (step && step.routeStart == null) step.routeStart = t0;
        let result;
        try {
          result = listener.call(this, event);
        } finally {
          if (step) {
            step.handlerSyncMs += now() - t0;
            if (result && typeof result.then === "function") result.then(() => afterRoute(step), () => afterRoute(step));
            else afterRoute(step);
          }
        }
        return result;
      };
      wrapped.set(listener, wrap);
      return nativeAdd.call(this, type, wrap, options);
    }
    return nativeAdd.call(this, type, listener, options);
  };
  EventTarget.prototype.removeEventListener = function (type, listener, options) {
    return nativeRemove.call(this, type, wrapped.get(listener) ?? listener, options);
  };

  nativeAdd.call(window, "pointerdown", (event) => {
    if (P.cur && P.cur.inputAt == null) P.cur.inputAt = event.timeStamp;
  }, true);
  nativeAdd.call(window, "click", (event) => {
    if (P.cur && P.cur.clickAt == null) P.cur.clickAt = event.timeStamp;
  }, true);

  const observe = (type, sink, map, extra = {}) => {
    try {
      new PerformanceObserver((list) => { for (const e of list.getEntries()) sink.push(map(e)); })
        .observe({ type, buffered: true, ...extra });
    } catch (_) {}
  };
  observe("event", P.events, (e) => ({ name: e.name, start: e.startTime, duration: e.duration,
    processingStart: e.processingStart, processingEnd: e.processingEnd }), { durationThreshold: 16 });
  observe("long-animation-frame", P.loaf, (e) => ({ start: e.startTime, duration: e.duration,
    renderStart: e.renderStart, styleAndLayoutStart: e.styleAndLayoutStart, blockingDuration: e.blockingDuration,
    scripts: e.scripts.map((s) => ({ invoker: s.invoker, invokerType: s.invokerType, source: s.sourceURL,
      fn: s.sourceFunctionName, start: s.startTime, duration: s.duration, forcedStyleAndLayout: s.forcedStyleAndLayoutDuration })) }));
  observe("longtask", P.longtasks, (e) => ({ start: e.startTime, duration: e.duration }));
  observe("paint", P.paint, (e) => ({ name: e.name, start: e.startTime }));

  // The page is usable once the Activities list is in the DOM from a loaded
  // configuration: the active view has activity rows and nothing loading.
  // Detected by a MutationObserver, not by requestAnimationFrame: an engine
  // that produces no frame for a while after load must not delay the first
  // interaction (the person can tap as soon as the list is there).
  const usable = () => {
    const view = document.querySelector("#main .view.active");
    return Boolean(view && view.querySelector(".act-row") && !view.querySelector(".m-spinner")
      && document.querySelector('.nav-item[data-tab="devices"]'));
  };
  const watcher = new NativeObserver(() => {
    if (P.usableAt == null && usable()) {
      P.usableAt = now();
      watcher.disconnect();
      requestAnimationFrame(() => { P.usableFrameAt = now(); });
    }
  });
  watcher.observe(document, { childList: true, subtree: true, attributes: true, attributeFilter: ["class", "hidden"] });
  // Optional (window.__navTrackFrames, set by a later init script): every
  // animation frame in the first seconds, so a gap shows when the engine
  // produced no frame. Off by default: a rAF callback in every frame keeps
  // the engine drawing, which the app alone wouldn't.
  P.frames = [];
  const tick = () => {
    P.frames.push(now());
    if (now() < 8000) requestAnimationFrame(tick);
  };
  requestAnimationFrame(() => { if (window.__navTrackFrames) tick(); });

  P.begin = (label) => {
    P.cur = { label, beginAt: now(), inputAt: null, clickAt: null, routeStart: null, routeEnd: null, handlerSyncMs: 0,
      frameAt: null, afterFrameAt: null, observersCount: 0, observersMs: 0, microtasksCount: 0, microtasksMs: 0 };
    return P.cur;
  };
  P.end = () => {
    const step = P.cur;
    step.endAt = now();
    P.steps.push(step);
    P.cur = null;
    return step;
  };
}

/** The scripted steps: what a person does after the page opens on Activities. */
export const WARM_ROUNDS = 3;

/**
 * Round 0 starts on Activities, right after the page became usable: every
 * step there is the first of its kind (cold). Rounds 1..3 repeat the same
 * five steps (warm). kind: first-tab, first-device, return, warm.
 */
export function steps(device) {
  const cycle = [
    { label: "Devices tab", kind: "first-tab", click: '.nav-item[data-tab="devices"]', ready: "#view-devices.active #deviceRows a.m-row" },
    { label: "device page", kind: "first-device", click: `#deviceRows a.m-row[href="#devices/${device}"]`, ready: "#view-devices.active .pad" },
    { label: "back to Devices", kind: "return", click: "#appbarBack", ready: "#view-devices.active #deviceRows a.m-row" },
    { label: "Activities tab", kind: "return", click: '.nav-item[data-tab="activities"]', ready: "#view-activities-home.active .act-row" },
    { label: "Remote tab", kind: "first-tab", click: '.nav-item[data-tab="remote"]', ready: "#view-remote.active > *" },
  ];
  const all = cycle.map((s) => ({ ...s, round: 0 }));
  for (let round = 1; round <= WARM_ROUNDS; round += 1) all.push(...cycle.map((s) => ({ ...s, kind: "warm", round })));
  return all;
}

async function clickPoint(page, selector) {
  return page.evaluate((s) => {
    const el = document.querySelector(s);
    if (!el) return null;
    let r = el.getBoundingClientRect();
    if (r.bottom > innerHeight || r.top < 0) {
      el.scrollIntoView({ block: "center" });
      r = el.getBoundingClientRect();
    }
    return { x: r.x + r.width / 2, y: r.y + r.height / 2 };
  }, selector);
}

const round1 = (v) => (v == null ? null : Math.round(v * 10) / 10);

/**
 * One cold run: a new browser context (empty cache and storage), the page
 * opened on #activities, the first step as soon as the probe sees the page
 * usable (no warm-up, nothing discarded), then the warm rounds.
 * gap: idle milliseconds between a step's frame and the next input (0: at once).
 */
export async function coldRun(browser, { base, device, viewport = PHONE, gap = 0, trace = null, init = null, stripIcons = false } = {}) {
  const context = await browser.newContext({ viewport, deviceScaleFactor: 1 });
  const page = await context.newPage();
  if (stripIcons) {
    // Diagnostic only: the same document without its page icons.
    await page.route(`${base}/`, async (route) => {
      const response = await route.fetch();
      const body = (await response.text()).replace(/<link rel="(icon|apple-touch-icon)"[^>]*>/g, "");
      await route.fulfill({ response, body });
    });
  }
  const rec = { requests: [], sockets: 0, loads: 0, errors: [] };
  page.on("request", (r) => rec.requests.push({ url: r.url(), at: Date.now() }));
  page.on("websocket", () => { rec.sockets += 1; });
  page.on("domcontentloaded", () => { rec.loads += 1; });
  page.on("pageerror", (e) => rec.errors.push(e.message));
  await page.addInitScript(navProbe);
  for (const script of [init].flat().filter(Boolean)) await page.addInitScript(script);
  if (trace) await trace.start(page);
  const opened = Date.now();
  await page.goto(`${base}/#activities`, { waitUntil: "commit" });
  // Polled on a short timer, not per frame (see the probe's usable()).
  await page.waitForFunction(() => window.__nav?.usableAt != null, null, { polling: 5, timeout: 30000 });
  const usableWall = Date.now();
  const bootstrap = await page.evaluate(() => {
    const nav = performance.getEntriesByType("navigation")[0];
    const resources = performance.getEntriesByType("resource");
    const P = window.__nav;
    return {
      responseEnd: nav?.responseEnd, domContentLoaded: nav?.domContentLoadedEventEnd, load: nav?.loadEventEnd || null,
      resources: resources.length,
      resourceBytes: resources.reduce((sum, r) => sum + (r.transferSize || r.encodedBodySize || 0), 0),
      lastResourceEnd: Math.max(0, ...resources.map((r) => r.responseEnd)),
      apiRequests: resources.filter((r) => /\/api\//.test(r.name)).map((r) => ({ path: new URL(r.name).pathname, start: r.startTime, end: r.responseEnd })),
      wsCreated: P.ws.createdAt, wsOpen: P.ws.openAt, wsFirstMessage: P.ws.firstMessageAt,
      firstPaint: P.paint.find((p) => p.name === "first-paint")?.start ?? null,
      firstContentfulPaint: P.paint.find((p) => p.name === "first-contentful-paint")?.start ?? null,
      usable: P.usableAt,
    };
  });
  const atUsable = { requests: rec.requests.length, sockets: rec.sockets, loads: rec.loads };
  const results = [];
  let previous = "activities";
  for (const step of steps(device)) {
    const point = await clickPoint(page, step.click);
    if (!point) throw new Error(`${step.label}: ${step.click} not found (after ${previous})`);
    await page.evaluate((label) => window.__nav.begin(label), step.label);
    await page.mouse.click(point.x, point.y);
    await page.waitForFunction((ready) => {
      const s = window.__nav.cur;
      return s && s.afterFrameAt != null && document.querySelector(ready);
    }, step.ready, { polling: "raf", timeout: 30000 });
    const s = await page.evaluate(() => window.__nav.end());
    results.push({ ...s, round: step.round, kind: step.kind });
    previous = step.label;
    if (gap) await page.waitForTimeout(gap);
  }
  // Let late Event Timing / LoAF entries arrive (they are delivered after the paint).
  await page.waitForTimeout(300);
  const late = await page.evaluate(() => {
    const P = window.__nav;
    const gaps = [];
    for (let i = 1; i < P.frames.length; i += 1) {
      const gap = P.frames[i] - P.frames[i - 1];
      if (gap > 50) gaps.push([Math.round(P.frames[i - 1]), Math.round(gap)]);
    }
    const images = performance.getEntriesByType("resource").filter((r) => r.name.includes("/activity-images/"))
      .map((r) => [Math.round(r.startTime), Math.round(r.responseEnd)]);
    return { events: P.events, loaf: P.loaf, longtasks: P.longtasks, observers: P.observers, microtasks: P.microtasks,
      usableFrameAt: P.usableFrameAt, frameGaps: gaps, images };
  });
  const navigation = {
    requests: rec.requests.length - atUsable.requests,
    requestUrls: rec.requests.slice(atUsable.requests).map((r) => new URL(r.url).pathname),
    sockets: rec.sockets - atUsable.sockets,
    loads: rec.loads - atUsable.loads,
  };
  if (trace) await trace.stop(page);
  await context.close();
  return {
    bootstrap: { ...bootstrap, wallMs: usableWall - opened, requests: atUsable.requests, sockets: atUsable.sockets,
      usableToFrameMs: late.usableFrameAt == null ? null : round1(late.usableFrameAt - bootstrap.usable),
      firstInputAfterUsableMs: results[0]?.inputAt == null ? null : round1(results[0].inputAt - bootstrap.usable) },
    // Frames more than 50 ms apart in the first 8 s: [time of the frame before, gap].
    frameGaps: late.frameGaps,
    // Activity image loads: [request start, response end], page time.
    imageLoads: late.images,
    steps: results.map((s, i) => analyse(s, results[i + 1]?.beginAt ?? Infinity, late)),
    navigation,
    errors: rec.errors,
  };
}

/** Per-step numbers from the raw marks, plus the engine's own entries in the step's window. */
function analyse(s, until, late) {
  const input = s.inputAt ?? s.clickAt;
  const inWindow = (t) => t >= s.beginAt && t < until;
  const events = late.events.filter((e) => inWindow(e.start) && /^(pointerdown|pointerup|click|mousedown|mouseup)$/.test(e.name));
  const loaf = late.loaf.filter((f) => inWindow(f.start) || (f.start < s.beginAt && f.start + f.duration > s.beginAt));
  return {
    label: s.label, kind: s.kind, round: s.round, at: Math.round(s.beginAt),
    inputToRouteMs: round1(s.routeStart - input),
    routeMs: round1(s.routeEnd - s.routeStart),
    handlerSyncMs: round1(s.handlerSyncMs),
    observersMs: round1(s.observersMs), observersCount: s.observersCount,
    microtasksMs: round1(s.microtasksMs), microtasksCount: s.microtasksCount,
    routeToFrameMs: round1(s.frameAt - s.routeEnd),
    frameToNextTaskMs: round1(s.afterFrameAt - s.frameAt),
    viewToFrameMs: round1(s.afterFrameAt - s.routeStart),
    inputToFrameMs: round1(s.afterFrameAt - input),
    eventTimingMs: events.length ? Math.max(...events.map((e) => e.duration)) : null,
    eventTiming: events.map((e) => ({ name: e.name, duration: e.duration, inputDelay: round1(e.processingStart - e.start),
      processing: round1(e.processingEnd - e.processingStart) })),
    loaf: loaf.map((f) => ({ duration: round1(f.duration), blocking: round1(f.blockingDuration),
      styleAndLayout: f.styleAndLayoutStart ? round1(f.start + f.duration - f.styleAndLayoutStart) : null,
      render: f.renderStart ? round1(f.start + f.duration - f.renderStart) : null,
      scripts: f.scripts.sort((a, b) => b.duration - a.duration).slice(0, 4)
        .map((x) => ({ ms: round1(x.duration), forcedStyle: round1(x.forcedStyleAndLayout), invoker: x.invoker, fn: x.fn,
          source: (x.source || "").replace(/^https?:\/\/[^/]+\//, "") })) })),
  };
}

export function stats(values) {
  const v = values.filter((x) => x != null).sort((a, b) => a - b);
  if (!v.length) return { n: 0 };
  const pick = (p) => v[Math.min(v.length - 1, Math.ceil((p / 100) * v.length) - 1)];
  return { n: v.length, min: v[0], median: pick(50), p95: pick(95), max: v[v.length - 1] };
}
