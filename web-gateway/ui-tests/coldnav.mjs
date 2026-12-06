// Cold and warm navigation of the original web app (tools/webui-sim, the
// hub UI's canonical source) and the gateway UI under the same conditions:
// the same probe (navprobe.mjs), scripted steps, fixture, viewport, engine
// and image state. Development only; nothing outside 127.0.0.1.
//
//   TARGETS="sim=http://127.0.0.1:18787,gateway=http://127.0.0.1:18090"
//     a gateway target may name its own fake hub control: name=url|control-url
//     (default CONTROL); every target whose name starts with "gateway" or that
//     has a control URL is a gateway: its fake hub gets the catalog and icons.
//   CONTROL=http://127.0.0.1:18091   the gateway's fake hub (sets the catalog and icons)
//   ENGINES=chromium,webkit  SAMPLES=5  FIXTURE=standard|large  IMAGES=symbols|stored
//   GAP=0 (idle ms between a step's frame and the next input)
//   FRESH=context|browser (a new context per sample in one browser per target
//         and engine, or a new browser per sample; either way each target's
//         first sample is the first context of a newly launched browser)
//   VARIANT=none|animations-off|observers-off (diagnostics only, never a fix)
//   STRIP_ICONS=1 (diagnostic: the document without its <link rel=icon/apple-touch-icon> tags)
//   TRACE=<dir> (Chromium: a performance trace of the first sample)
//   FRAMES=1 (log every animation frame of the first 8 s: frame gaps)
//   OUT=<file.json>
//
// The original app serves its own fixture file: for FIXTURE=large, run a
// copy of tools/webui-sim whose fixtures/activity-config.json is the output
// of `node coldnav.mjs fixture large <file>` (its public/ unchanged).
//
// Images: the original app has no activity images; "symbols" gives the
// gateway a hub without the image API (no image requests, the symbols), as
// an older hub. "stored" stores an icon for every activity with an ImageKey.

import fs from "node:fs";
import path from "node:path";
import { chromium, webkit } from "playwright";
import { CONTROL, GATEWAY, LG_TV, iconsFor, largeConfig, simFixture, waitFor } from "./lib.mjs";
import { PHONE, coldRun, stats } from "./navprobe.mjs";

const env = process.env;

if (process.argv[2] === "fixture") {
  fs.writeFileSync(process.argv[4], JSON.stringify(process.argv[3] === "large" ? largeConfig({ icons: true }) : simFixture()));
  process.exit(0);
}

const TARGETS = (env.TARGETS ?? `gateway=${GATEWAY}`).split(",").map((t) => {
  const [name, rest] = t.split("=");
  const [url, controlUrl] = rest.split("|");
  const gateway = Boolean(controlUrl) || name.startsWith("gateway");
  return { name, url, control: gateway ? controlUrl ?? CONTROL : null };
});

async function control(target, route, body) {
  const response = await fetch(`${target.control}/control/${route}`, { method: "POST",
    headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  if (!response.ok) throw new Error(`control ${route}: ${response.status}`);
  return response.json();
}
const ENGINES = (env.ENGINES ?? "chromium,webkit").split(",");
const SAMPLES = Number(env.SAMPLES ?? 5);
const FIXTURE = env.FIXTURE ?? "standard";
const IMAGES = env.IMAGES ?? "symbols";
const GAP = Number(env.GAP ?? 0);
const FRESH = env.FRESH ?? "context";
const VARIANT = env.VARIANT ?? "none";
const FRAMES = env.FRAMES === "1";
const ICON_SIZE = FIXTURE === "large" ? [256, 256] : [70, 70];

const VARIANTS = {
  none: null,
  // Diagnostic: the web app's entrance animations (view-in, rise) off.
  "animations-off": () => {
    const style = document.createElement("style");
    style.textContent = "*,*::before,*::after{animation:none!important;transition:none!important}";
    document.documentElement.append(style);
  },
  // Diagnostic: MutationObservers never fire (the gateway adapters then only run on state changes).
  "observers-off": () => {
    window.MutationObserver = class { observe() {} disconnect() {} takeRecords() { return []; } };
  },
};

async function gatewayCatalog(target, config) {
  const revision = config.revision;
  const current = await (await fetch(`${target.url}/api/catalog`)).json().catch(() => null);
  if (current?.revision !== revision) {
    await control(target, "config", { config });
    await waitFor(async () => (await (await fetch(`${target.url}/api/catalog`)).json()).revision === revision,
      { timeout: 20000, what: "catalog" });
  }
}

async function gatewayImages(target, config) {
  const gatewayState = async () => (await (await fetch(`${target.url}/api/state`)).json()).state;
  const before = (await gatewayState()).images.version;
  await control(target, "images", { reset: true });
  if (IMAGES === "stored") await control(target, "images", { store: iconsFor(config, ICON_SIZE) });
  else await control(target, "images", { api: false });
  // A new image generation, so nothing of the previous state is reused.
  await control(target, "drop", {});
  await waitFor(async () => {
    const s = await gatewayState();
    return s.images.version !== before && s.activity.fresh && s.hub.connection === "online";
  }, { timeout: 10000, what: "new image generation" });
  if (IMAGES === "symbols") {
    await waitFor(async () => (await gatewayState()).images.status === "unsupported",
      { timeout: 10000, what: "image API absent" }).catch(() => {});
  }
}

function summarize(samples) {
  const pick = (filter, field) => stats(samples.flatMap((s) => s.steps.filter(filter).map((x) => x[field])));
  const groups = {
    "first tab change: Devices": (x) => x.round === 0 && x.label === "Devices tab",
    "first device page": (x) => x.round === 0 && x.label === "device page",
    "return: back to Devices": (x) => x.round === 0 && x.label === "back to Devices",
    "return: Activities tab": (x) => x.round === 0 && x.label === "Activities tab",
    "first tab change: Remote": (x) => x.round === 0 && x.label === "Remote tab",
    "round 1 (second visit)": (x) => x.round === 1,
    "warm (rounds 2-3)": (x) => x.round >= 2,
  };
  const fields = ["inputToFrameMs", "viewToFrameMs", "eventTimingMs", "inputToRouteMs", "routeMs", "observersMs", "routeToFrameMs", "frameToNextTaskMs"];
  const out = {};
  for (const [name, filter] of Object.entries(groups)) {
    out[name] = Object.fromEntries(fields.map((f) => [f, pick(filter, f)]));
    out[name].rawInputToFrameMs = samples.map((s) => s.steps.filter(filter).map((x) => x.inputToFrameMs));
  }
  const b = (f) => stats(samples.map((s) => s.bootstrap[f]));
  out.bootstrap = { usable: b("usable"), responseEnd: b("responseEnd"), domContentLoaded: b("domContentLoaded"),
    firstContentfulPaint: b("firstContentfulPaint"), wsFirstMessage: b("wsFirstMessage"), resources: b("resources"),
    resourceBytes: b("resourceBytes"), wallMs: b("wallMs"), usableToFrameMs: b("usableToFrameMs"),
    firstInputAfterUsableMs: b("firstInputAfterUsableMs") };
  out.over100 = samples.flatMap((s, i) => s.steps.filter((x) => x.inputToFrameMs >= 100)
    .map((x) => ({ sample: i, round: x.round, label: x.label, inputToFrameMs: x.inputToFrameMs, eventTimingMs: x.eventTimingMs })));
  out.navigation = { requests: samples.reduce((n, s) => n + s.navigation.requests, 0),
    sockets: samples.reduce((n, s) => n + s.navigation.sockets, 0), loads: samples.reduce((n, s) => n + s.navigation.loads, 0),
    requestPaths: [...new Set(samples.flatMap((s) => s.navigation.requestUrls))] };
  return out;
}

const report = { fixture: FIXTURE, images: IMAGES, gap: GAP, fresh: FRESH, variant: VARIANT, viewport: PHONE,
  iconSize: IMAGES === "stored" ? ICON_SIZE : null, runs: [] };
const config = FIXTURE === "large" ? largeConfig({ icons: true }) : simFixture();

for (const target of TARGETS.filter((t) => t.control)) {
  await control(target, "reset", {});
  await gatewayCatalog(target, config);
  await control(target, "state", { activityId: "-1", activityStatus: 0 });
  await gatewayImages(target, config);
}

for (const engineName of ENGINES) {
  const engine = { chromium, webkit }[engineName];
  let browser = null;
  for (const target of TARGETS) {
    if (FRESH !== "browser") browser = await engine.launch();
    const samples = [];
    for (let i = 0; i < SAMPLES; i += 1) {
      if (FRESH === "browser") browser = await engine.launch();
      let trace = null;
      if (env.TRACE && engineName === "chromium" && i === 0) {
        fs.mkdirSync(env.TRACE, { recursive: true });
        const file = path.join(env.TRACE, `${target.name}-${FIXTURE}-${IMAGES}-${VARIANT}.trace.json`);
        trace = {
          start: (page) => browser.startTracing(page, { path: file, screenshots: false,
            categories: ["devtools.timeline", "disabled-by-default-devtools.timeline", "v8.execute", "blink.user_timing", "loading"] }),
          stop: () => browser.stopTracing(),
        };
      }
      const variant = VARIANTS[VARIANT];
      const init = FRAMES ? (variant ? [() => { window.__navTrackFrames = true; }, variant] : [() => { window.__navTrackFrames = true; }]) : variant;
      samples.push(await coldRun(browser, { base: target.url, device: LG_TV, gap: GAP, trace, init, stripIcons: env.STRIP_ICONS === "1" }));
      if (FRESH === "browser") await browser.close();
    }
    const version = browser?.isConnected() ? browser.version() : "";
    if (FRESH !== "browser") await browser.close();
    const run = { target: target.name, url: target.url, engine: `${engineName} ${version}`.trim(), summary: summarize(samples), samples };
    report.runs.push(run);
    const s = run.summary;
    const fmt = (st) => (st.n ? `${st.median}/${st.p95}/${st.max}` : "-");
    console.log(`\n== ${target.name} ${engineName} fixture=${FIXTURE} images=${IMAGES} gap=${GAP} fresh=${FRESH} variant=${VARIANT} samples=${SAMPLES}`);
    console.log(`bootstrap usable med/p95/max ${fmt(s.bootstrap.usable)} ms (responseEnd ${fmt(s.bootstrap.responseEnd)}, DCL ${fmt(s.bootstrap.domContentLoaded)}, FCP ${fmt(s.bootstrap.firstContentfulPaint)}, ws 1st msg ${fmt(s.bootstrap.wsFirstMessage)})`);
    for (const [name, g] of Object.entries(s)) {
      if (!g.inputToFrameMs) continue;
      console.log(`${name.padEnd(28)} input->frame ${fmt(g.inputToFrameMs).padEnd(18)} event ${fmt(g.eventTimingMs).padEnd(14)} route ${fmt(g.routeMs).padEnd(16)} observers ${fmt(g.observersMs).padEnd(12)} route->rAF ${fmt(g.routeToFrameMs).padEnd(16)} rAF->task ${fmt(g.frameToNextTaskMs)}`);
    }
    console.log(`usable->next frame ${fmt(s.bootstrap.usableToFrameMs)} ms; usable->first input ${fmt(s.bootstrap.firstInputAfterUsableMs)} ms`);
    console.log(`cold raw input->frame per sample: ${JSON.stringify(samples.map((x) => x.steps.filter((y) => y.round === 0).map((y) => y.inputToFrameMs)))}`);
    if (FRAMES) console.log(`frame gaps >50 ms per sample [at, ms]: ${JSON.stringify(samples.map((x) => x.frameGaps))}`);
    console.log(`cold step start times per sample: ${JSON.stringify(samples.map((x) => x.steps.filter((y) => y.round === 0).map((y) => y.at)))}`);
    if (IMAGES === "stored") console.log(`image loads per sample (n, first start, last end): ${JSON.stringify(samples.map((x) => [x.imageLoads.length, Math.min(...x.imageLoads.map((i) => i[0])), Math.max(...x.imageLoads.map((i) => i[1]))]))}`);
    console.log(`>=100 ms: ${s.over100.length} of ${samples.reduce((n, x) => n + x.steps.length, 0)} steps; navigation: requests ${s.navigation.requests} ${JSON.stringify(s.navigation.requestPaths)}, sockets ${s.navigation.sockets}, loads ${s.navigation.loads}`);
  }
}

if (env.OUT) {
  fs.mkdirSync(path.dirname(env.OUT), { recursive: true });
  fs.writeFileSync(env.OUT, JSON.stringify(report, null, 2) + "\n");
}
