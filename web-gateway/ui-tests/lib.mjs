// Shared helpers for the gateway UI tests (development only).
//
// The tests need the development server (tests/devserver.py) on 127.0.0.1:
//   GATEWAY=http://127.0.0.1:18090  CONTROL=http://127.0.0.1:18091
// and read the repository (REPO, default /repo) for the web app's fixture.

import fs from "node:fs";
import os from "node:os";
import path from "node:path";

export const GATEWAY = process.env.GATEWAY ?? "http://127.0.0.1:18090";
export const CONTROL = process.env.CONTROL ?? "http://127.0.0.1:18091";
export const REPO = process.env.REPO ?? "/repo";
export const SIM_FIXTURE = path.join(REPO, "tools/webui-sim/fixtures/activity-config.json");
export const RESULTS = process.env.RESULTS ?? path.join(os.tmpdir(), "gateway-ui-results");
fs.mkdirSync(RESULTS, { recursive: true });

export const SMART_TV = "48113650";
export const SHIELD = "48113644";
export const MUSIC = "49051068";
export const LG_TV = "74521691";
export const AMP = "81897247";
export const BT_CONSOLE = "66690268";

export const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

export async function control(route, body) {
  const response = await fetch(`${CONTROL}/control/${route}`, body === undefined ? {} : {
    method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body),
  });
  if (!response.ok) throw new Error(`control ${route}: ${response.status}`);
  return response.json();
}

export function simFixture() {
  return JSON.parse(fs.readFileSync(SIM_FIXTURE, "utf8"));
}

/**
 * A larger catalog in the hub's shape: the hub's device limit (32), many
 * commands and activities. icons: give every activity its own ImageKey
 * (upstream PR #237's activity images), so each tile can show an image.
 */
export function largeConfig({ icons = false } = {}) {
  const config = simFixture();
  const devices = config.deviceList.DevicesWithFeatures;
  const template = devices.find((d) => String(d.Device["Id-"]) === LG_TV);
  for (let i = devices.length; i < 32; i += 1) {
    const copy = structuredClone(template);
    copy.Device["Id-"] = 70000000 + i;
    copy.Device.Name = `Room ${i} TV`;
    copy.Commands = [...copy.Commands, ...Array.from({ length: 240 }, (_, n) => ({ ...copy.Commands[0], Name: `Extra${i}x${n}`, KeyCode: undefined }))];
    devices.push(copy);
  }
  const activities = config.activityList.Activities;
  const base = activities.find((a) => String(a["Id-"]) === SMART_TV);
  const maps = config.mapList.ButtonMaps.filter((m) => String(m["ActivityId-"]) === SMART_TV);
  for (let i = 0; i < 20; i += 1) {
    const id = 60000000 + i;
    activities.push({ ...structuredClone(base), "Id-": id, Name: `Scene ${i}`, ActivityOrder: 10 + i });
    for (const map of maps) {
      config.mapList.ButtonMaps.push({ ...structuredClone(map), "ActivityId-": id,
        ButtonMapIdentifier: map.ButtonMapIdentifier.replace(SMART_TV, String(id)) });
    }
  }
  if (icons) {
    for (const activity of activities) activity.ImageKey ??= `Activity/scene-${activity["Id-"]}.png`;
  }
  config.revision = icons ? "large-catalog-icons" : "large-catalog";
  return config;
}

/** Icons for the fake hub (POST /control/images {store}) for every activity with an ImageKey. */
export function iconsFor(config, size = [70, 70]) {
  const store = {};
  for (const [i, activity] of config.activityList.Activities.entries()) {
    const name = /^Activity\/(.+)\.png$/.exec(activity.ImageKey ?? "")?.[1];
    if (name) store[name] = { rgb: [40 + ((i * 53) % 180), 90 + ((i * 29) % 120), 160 - ((i * 17) % 100)], size };
  }
  return store;
}

/** Put the fake hub back: the sim fixture, everything off, no delays. */
export async function resetHub() {
  await control("gateway-down", { down: false });
  await control("reset", {});
  await control("images", { reset: true });
  const stats = await control("stats");
  const current = await (await fetch(`${GATEWAY}/api/catalog`)).json().catch(() => null);
  const fixture = simFixture();
  if (!current || current.revision !== fixture.revision || current.devices?.length !== fixture.deviceList.DevicesWithFeatures.length) {
    await control("config", { config: fixture });
    await waitFor(async () => (await (await fetch(`${GATEWAY}/api/catalog`)).json()).revision === fixture.revision);
  }
  if (stats.state.activityId !== "-1" || stats.state.activityStatus !== 0) {
    await control("state", { activityId: "-1", activityStatus: 0 });
  }
  await control("reset", {});
}

export async function waitFor(predicate, { timeout = 5000, step = 25, what = "condition" } = {}) {
  const until = Date.now() + timeout;
  for (;;) {
    if (await predicate()) return;
    if (Date.now() > until) throw new Error(`timed out waiting for ${what}`);
    await sleep(step);
  }
}

/** The gateway's state as /api/state gives it. */
export async function gatewayState() {
  return (await (await fetch(`${GATEWAY}/api/state`)).json());
}

/** A new hub connection: the gateway starts a new image generation and forgets what it knew. */
export async function reconnectHub() {
  const before = (await gatewayState()).state.images.version;
  await control("drop", {});
  await waitFor(async () => {
    const { state } = await gatewayState();
    return state.images.version !== before && state.activity.fresh && state.hub.connection === "online";
  }, { timeout: 8000, what: "new hub connection" });
}

export async function hubFrames(filter = () => true) {
  return (await control("frames")).filter(filter);
}

export const holdFrames = (frames) => frames.filter((f) => f.cmd === "harmony.engine?holdaction")
  .map((f) => `${f.params.status}:${JSON.parse(f.params.action).command}`);

const IMAGE_PATH = "/activity-images/";

/**
 * HTTP requests other than activity icons. An icon is fetched when its
 * image generation is new (a new hub connection, a gateway restart, new
 * content), never on navigation; everything else must come over the socket.
 */
export function appRequests(rec) {
  return rec.requests.filter((u) => !u.includes(IMAGE_PATH));
}

/**
 * Console and page errors, without the browser's "Failed to load resource"
 * line for an activity icon the hub doesn't have (its 404 is the expected
 * fallback to the symbol). Any other failed response is reported.
 */
export function pageErrors(rec) {
  const other = rec.failed.filter((f) => !f.url.includes(IMAGE_PATH));
  return [
    ...rec.errors.filter((e) => !/^Failed to load resource: the server responded with a status of 404/.test(e)),
    ...other.map((f) => `HTTP ${f.status} ${f.url}`),
  ];
}

/**
 * Open the gateway UI with everything recorded: HTTP requests, WebSockets,
 * frames the page sent and received, navigations, console errors.
 *
 * holdBack(frame) (optional) routes the page's socket through the test:
 * a frame the page sends for which it returns true is kept back (the
 * gateway never sees it, so its answer never comes), as for a gateway that
 * is slow to answer; every other frame passes both ways unchanged. The
 * kept frames are in rec.heldBack. contextOptions are added to the browser
 * context's (for example hasTouch for touch input).
 */
export async function openGateway(browser, { hash = "#remote", viewport = { width: 390, height: 844 }, init, holdBack, contextOptions = {} } = {}) {
  const context = await browser.newContext({ viewport, deviceScaleFactor: 1, ...contextOptions });
  const page = await context.newPage();
  const rec = { requests: [], sockets: [], sent: [], received: [], loads: 0, errors: [], failed: [], heldBack: [] };
  if (holdBack) {
    await page.routeWebSocket(/\/ws$/, (route) => {
      const server = route.connectToServer();
      route.onMessage((message) => {
        let frame = null;
        try { frame = JSON.parse(message); } catch (_) {}
        if (frame && holdBack(frame)) rec.heldBack.push({ at: Date.now(), ...frame });
        else server.send(message);
      });
      server.onMessage((message) => route.send(message));
    });
  }
  page.on("request", (r) => rec.requests.push(r.url()));
  page.on("response", (r) => { if (r.status() >= 400) rec.failed.push({ url: r.url(), status: r.status() }); });
  // Document loads only: hash routing within the page is not a load.
  page.on("domcontentloaded", () => { rec.loads += 1; });
  page.on("pageerror", (e) => rec.errors.push(e.message));
  page.on("console", (m) => { if (m.type() === "error") rec.errors.push(m.text()); });
  page.on("websocket", (ws) => {
    const entry = { url: ws.url(), closed: false, opened: Date.now() };
    rec.sockets.push(entry);
    ws.on("close", () => { entry.closed = true; });
    ws.on("framesent", (f) => rec.sent.push({ at: Date.now(), ...JSON.parse(f.payload) }));
    ws.on("framereceived", (f) => {
      try { rec.received.push({ at: Date.now(), ...JSON.parse(f.payload) }); } catch (_) {}
    });
  });
  await page.addInitScript(() => {
    // Event Timing: input to the next paint, as the browser measures it.
    window.__events = [];
    try {
      new PerformanceObserver((list) => {
        for (const e of list.getEntries()) window.__events.push({ name: e.name, start: e.startTime, duration: e.duration,
          processing: e.processingEnd - e.processingStart, target: e.target?.dataset?.tab ?? e.target?.closest?.("[data-tab]")?.dataset?.tab ?? "" });
      }).observe({ type: "event", durationThreshold: 16, buffered: true });
    } catch (_) {}
    // A clock the tests can move forward (a long background stay).
    window.__shift = 0;
    const realNow = Date.now.bind(Date);
    Date.now = () => realNow() + window.__shift;
    // Page visibility the tests can switch (backgrounding, iOS suspension).
    window.__hidden = false;
    Object.defineProperty(Document.prototype, "hidden", { get: () => window.__hidden, configurable: true });
    Object.defineProperty(Document.prototype, "visibilityState", { get: () => (window.__hidden ? "hidden" : "visible"), configurable: true });
  });
  if (init) await page.addInitScript(init);
  await page.goto(`${GATEWAY}/${hash}`);
  await waitFor(() => page.evaluate(() => Boolean(document.querySelector("#main .view.active")) && !document.querySelector(".m-spinner, .m-center")), { what: "first render" });
  await waitFor(() => rec.received.some((f) => f.type === "hello"), { what: "hello" });
  return { context, page, rec };
}

/** Switch the page's visibility the way a phone does when the app goes to the background. */
export async function setHidden(page, hidden) {
  await page.evaluate((h) => {
    window.__hidden = h;
    document.dispatchEvent(new Event("visibilitychange"));
  }, hidden);
}

/** Go to a route the way the web app's links do (the tab bar is hidden on sub-pages). */
export async function go(page, hash) {
  await page.evaluate((h) => { location.hash = h; }, hash);
  await page.waitForFunction((h) => location.hash === h && document.querySelector("#main .view.active"), hash);
}

export function writeResult(name, data) {
  fs.writeFileSync(path.join(RESULTS, `${name}.json`), JSON.stringify(data, null, 2) + "\n");
}

/** The UI's files exactly as the gateway serves them, in a directory node can import from. */
export async function stageFromGateway() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "gateway-ui-"));
  const page = await (await fetch(`${GATEWAY}/`)).text();
  const modules = [...page.matchAll(/rel="modulepreload" href="([^"]+)"/g)].map((m) => m[1]);
  for (const module of modules) {
    const file = path.join(dir, module);
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, Buffer.from(await (await fetch(`${GATEWAY}/${module}`)).arrayBuffer()));
  }
  fs.writeFileSync(path.join(dir, "package.json"), '{"type":"module"}\n');
  return dir;
}

/** A scripted WebSocket for the model tests in node: the test opens, delivers and drops it. */
export class FakeSocket {
  static all = [];
  constructor(url) {
    this.url = url;
    this.readyState = 0;
    this.sent = [];
    FakeSocket.all.push(this);
  }
  send(text) {
    if (this.readyState !== 1) throw new Error("not open");
    this.sent.push(JSON.parse(text));
  }
  close() {
    this.readyState = 3;
  }
  open() {
    this.readyState = 1;
    this.onopen?.();
  }
  deliver(frame) {
    this.onmessage?.({ data: JSON.stringify(frame) });
  }
  drop() {
    this.readyState = 3;
    this.onclose?.({ code: 1006 });
  }
  ops(op) {
    return this.sent.filter((f) => f.op === op);
  }
}

export function median(values) {
  const sorted = [...values].sort((a, b) => a - b);
  return sorted.length ? sorted[Math.floor(sorted.length / 2)] : null;
}

export function percentile(values, p) {
  const sorted = [...values].sort((a, b) => a - b);
  return sorted.length ? sorted[Math.min(sorted.length - 1, Math.ceil((p / 100) * sorted.length) - 1)] : null;
}
