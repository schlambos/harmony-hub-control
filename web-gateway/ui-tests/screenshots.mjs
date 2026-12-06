// Screenshots of the original web app (tools/webui-sim, the hub UI's
// canonical source) and the web gateway's UI in the same fixture state and
// viewport, with a pixel comparison of each pair. Development only.
//
// Needs both servers running on 127.0.0.1 (nothing else is contacted):
//   SIM=http://127.0.0.1:18787      node tools/webui-sim/server.mjs (PORT=18787)
//   GATEWAY=http://127.0.0.1:18090  python tests/devserver.py --port 18090 --control-port 18091
//   CONTROL=http://127.0.0.1:18091
//   OUT=<directory for the PNGs and index.md>
// Both use tools/webui-sim/fixtures/activity-config.json.

import { createHash } from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { chromium, webkit } from "playwright";

const SIM = process.env.SIM ?? "http://127.0.0.1:18787";
const GATEWAY = process.env.GATEWAY ?? "http://127.0.0.1:18090";
const CONTROL = process.env.CONTROL ?? "http://127.0.0.1:18091";
const OUT = process.env.OUT ?? "screenshots";
const ENGINES = (process.env.ENGINES ?? "chromium").split(",");

const VIEWPORTS = [
  { name: "phone-portrait", width: 390, height: 844, deviceScaleFactor: 3, isMobile: true, hasTouch: true },
  { name: "phone-landscape", width: 844, height: 390, deviceScaleFactor: 3, isMobile: true, hasTouch: true },
  { name: "desktop", width: 1280, height: 800, deviceScaleFactor: 1, isMobile: false, hasTouch: false },
];

const RUNNING = "48113650"; // Smart TV
const DEVICE = "74521691"; // LG TV

const STATES = [
  { name: "remote-off", activity: "-1", hash: "#remote" },
  { name: "activities-off", activity: "-1", hash: "#activities" },
  { name: "devices", activity: "-1", hash: "#devices" },
  { name: "device-remote", activity: "-1", hash: `#devices/${DEVICE}` },
  { name: "device-commands", activity: "-1", hash: `#devices/${DEVICE}`, click: '[data-tab="commands"]' },
  { name: "remote-running", activity: RUNNING, hash: "#remote" },
  { name: "remote-more-keys", activity: RUNNING, hash: "#remote", click: '[data-act="more"]', mobileOnly: true },
  { name: "activities-running", activity: RUNNING, hash: "#activities" },
  // Activity icons (upstream PR #237's remote images), gateway only: the canonical
  // web app has no image tiles, so these pairs differ exactly in the icon tiles.
  { name: "remote-off-icons", activity: "-1", hash: "#remote", icons: "stored" },
  { name: "activities-running-icons", activity: RUNNING, hash: "#activities", icons: "stored" },
  { name: "remote-switcher-icons", activity: RUNNING, hash: "#remote", click: '[data-act="switch"]', icons: "stored" },
  // The fallback: a hub without the image API keeps the original symbols (no difference expected).
  { name: "remote-off-icons-unavailable", activity: "-1", hash: "#remote", icons: "unavailable" },
];

async function post(url, body, form = false) {
  const response = await fetch(url, form
    ? { method: "POST", body: new URLSearchParams(body) }
    : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  if (!response.ok) throw new Error(`${url}: ${response.status}`);
  return response.json().catch(() => ({}));
}

async function setActivity(id) {
  await post(`${SIM}/api/activity-run`, { activityId: id }, true);
  await post(`${CONTROL}/control/state`, { activityId: id, activityStatus: id === "-1" ? 0 : 2 });
}

// The sim fixture's activities with an ImageKey (Logitech-style names), and the
// plain test images the fake hub stores for them.
const FIXTURE_ICONS = {
  "66036252-0247-11E7-93AE-92361F002671": { rgb: [38, 120, 190] }, // NVIDIA Shield
  "9B0478B4-CB51-4CC8-B58E-682033DFC8EF": { rgb: [200, 90, 40] }, // Steam Deck
};

async function imagesVersion() {
  return (await (await fetch(`${GATEWAY}/api/state`)).json()).state.images.version;
}

/** The fake hub's icons for one state: none stored (the default), stored, or no image API at all. */
async function setIcons(mode = "missing") {
  const before = await imagesVersion();
  await post(`${CONTROL}/control/images`, { reset: true });
  if (mode === "stored") await post(`${CONTROL}/control/images`, { store: FIXTURE_ICONS });
  if (mode === "unavailable") await post(`${CONTROL}/control/images`, { api: false });
  // A new image generation, so nothing from the previous state is reused.
  await post(`${CONTROL}/control/drop`, {});
  for (let i = 0; i < 200 && (await imagesVersion().catch(() => before)) === before; i += 1) {
    await new Promise((resolve) => setTimeout(resolve, 50));
  }
  await new Promise((resolve) => setTimeout(resolve, 300));
}

const sha256 = (buffer) => createHash("sha256").update(buffer).digest("hex");

async function settle(page) {
  await page.waitForLoadState("networkidle").catch(() => {});
  await page.evaluate(() => document.fonts?.ready);
  await page.waitForTimeout(600);
}

async function shoot(context, base, state, file, { original }) {
  const page = await context.newPage();
  await page.goto(`${base}/${state.hash}`);
  await settle(page);
  if (original) {
    // The hub build drops the simulator's chip (tools/package_harmony_shell.sh); so does the gateway.
    await page.evaluate(() => document.querySelector(".sim-chip")?.remove());
  }
  if (state.click) {
    await page.click(state.click);
    await settle(page);
  }
  // No caret or hover left over from navigation.
  await page.mouse.move(0, 0);
  await page.evaluate(() => document.activeElement?.blur?.());
  const png = await page.screenshot({ path: file, animations: "disabled", caret: "hide" });
  await page.close();
  return png;
}

async function compare(context, a, b, diffFile) {
  const page = await context.newPage();
  const result = await page.evaluate(async ([left, right]) => {
    const load = (b64) => new Promise((resolve, reject) => {
      const img = new Image();
      img.onload = () => resolve(img);
      img.onerror = reject;
      img.src = `data:image/png;base64,${b64}`;
    });
    const [x, y] = await Promise.all([load(left), load(right)]);
    const width = Math.max(x.width, y.width);
    const height = Math.max(x.height, y.height);
    const read = (img) => {
      const canvas = document.createElement("canvas");
      canvas.width = width;
      canvas.height = height;
      const ctx = canvas.getContext("2d");
      ctx.drawImage(img, 0, 0);
      return ctx.getImageData(0, 0, width, height);
    };
    const p = read(x);
    const q = read(y);
    const out = new ImageData(width, height);
    let differing = 0;
    let box = null;
    for (let i = 0; i < p.data.length; i += 4) {
      const delta = Math.max(Math.abs(p.data[i] - q.data[i]), Math.abs(p.data[i + 1] - q.data[i + 1]),
        Math.abs(p.data[i + 2] - q.data[i + 2]), Math.abs(p.data[i + 3] - q.data[i + 3]));
      const pixel = i / 4;
      if (delta > 8) {
        differing += 1;
        const px = pixel % width;
        const py = Math.floor(pixel / width);
        box = box ? { x0: Math.min(box.x0, px), y0: Math.min(box.y0, py), x1: Math.max(box.x1, px), y1: Math.max(box.y1, py) }
          : { x0: px, y0: py, x1: px, y1: py };
        out.data.set([255, 0, 64, 255], i);
      } else {
        const g = (p.data[i] + p.data[i + 1] + p.data[i + 2]) / 3;
        out.data.set([g * 0.35, g * 0.35, g * 0.35, 255], i);
      }
    }
    const canvas = document.createElement("canvas");
    canvas.width = width;
    canvas.height = height;
    canvas.getContext("2d").putImageData(out, 0, 0);
    return {
      width, height, differing, total: width * height,
      sizes: [[x.width, x.height], [y.width, y.height]],
      box, diff: canvas.toDataURL("image/png").split(",")[1],
    };
  }, [a.toString("base64"), b.toString("base64")]);
  fs.writeFileSync(diffFile, Buffer.from(result.diff, "base64"));
  await page.close();
  delete result.diff;
  return result;
}

const rows = [];
fs.mkdirSync(OUT, { recursive: true });
for (const engineName of ENGINES) {
  const engine = { chromium, webkit }[engineName];
  const browser = await engine.launch();
  const version = browser.version();
  for (const viewport of VIEWPORTS) {
    const options = { viewport: { width: viewport.width, height: viewport.height }, deviceScaleFactor: viewport.deviceScaleFactor,
      colorScheme: "dark", reducedMotion: "reduce" };
    if (engineName === "chromium") Object.assign(options, { isMobile: viewport.isMobile, hasTouch: viewport.hasTouch });
    const context = await browser.newContext(options);
    for (const state of STATES) {
      if (state.mobileOnly && !viewport.isMobile) continue;
      await setIcons(state.icons);
      await setActivity(state.activity);
      const stem = `${engineName}-${viewport.name}-${state.name}`;
      const originalFile = path.join(OUT, `${stem}-original.png`);
      const gatewayFile = path.join(OUT, `${stem}-gateway.png`);
      const original = await shoot(context, SIM, state, originalFile, { original: true });
      const gateway = await shoot(context, GATEWAY, state, gatewayFile, { original: false });
      const result = await compare(context, original, gateway, path.join(OUT, `${stem}-diff.png`));
      rows.push({ engine: `${engineName} ${version}`, viewport: `${viewport.width}x${viewport.height}@${viewport.deviceScaleFactor}x`,
        state: state.name, hash: state.hash, click: state.click ?? "", icons: state.icons ?? "missing", stem, original: sha256(original), gateway: sha256(gateway), ...result });
      console.log(`${stem}: ${result.differing} of ${result.total} pixels differ${result.box ? ` in ${JSON.stringify(result.box)}` : ""}`);
    }
    await context.close();
  }
  await browser.close();
}
await setActivity("-1");
await setIcons();
fs.writeFileSync(path.join(OUT, "results.json"), JSON.stringify(rows, null, 2) + "\n");
