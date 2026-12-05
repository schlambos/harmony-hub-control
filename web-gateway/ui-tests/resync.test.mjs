// The gateway UI in a real browser against the gateway and the local fake
// hub (tests/devserver.py), for three cases the step-04 review found:
// PowerOff and releases while ordinary commands wait; a reconnected hub
// that hasn't reported its state yet; a restarted gateway whose catalog
// isn't loaded (yet). Development only; no real hub.
//
// BROWSER=chromium (default) or webkit. Screenshots and timings go to RESULTS.

import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import test from "node:test";
import { chromium, webkit } from "playwright";
import {
  GATEWAY, LG_TV, MUSIC, RESULTS, SMART_TV, appRequests, control, gatewayState, go, holdFrames, hubFrames, openGateway, pageErrors,
  percentile, resetHub, sleep, waitFor, writeResult,
} from "./lib.mjs";

const ENGINE = process.env.BROWSER ?? "chromium";
const SYNCING = "Waiting for your hub's current state…";
const SHOTS = path.join(RESULTS, "resync-screens");
fs.mkdirSync(SHOTS, { recursive: true });
let browser;

test.before(async () => {
  browser = await { chromium, webkit }[ENGINE].launch();
});
test.after(async () => {
  await browser?.close();
  await resetHub();
});
test.beforeEach(async () => {
  await resetHub();
});

const text = (page, selector) => page.evaluate((s) => document.querySelector(s)?.textContent?.trim() ?? null, selector);
const bannerText = (page) => page.evaluate(() => {
  const banner = document.getElementById("connBanner");
  return banner.hidden ? "" : banner.textContent.trim();
});
const shot = (page, name) => page.screenshot({ path: path.join(SHOTS, `${ENGINE}-${name}.png`) });
const modelOf = (page) => page.evaluate(() => import("/js/state.js").then((hub) => ({
  currentId: hub.state.currentId, confirmedId: hub.state.confirmedId, reachable: hub.state.reachable,
  hubConnected: hub.state.hubConnected, stateFresh: hub.state.stateFresh, configLoaded: hub.state.configLoaded,
  catalogVersion: hub.gatewayInfo.catalogVersion, activities: hub.activities().length, devices: hub.devices().length,
})));

async function startOnHub(id) {
  await control("state", { activityId: id, activityStatus: id === "-1" ? 0 : 2 });
}

/** Click a tab and read what the first frame after the view change shows. */
async function switchAndRead(page, tab, read) {
  return page.evaluate(async ([t, r]) => {
    const changed = new Promise((resolve) => addEventListener("hashchange", resolve, { once: true }));
    document.querySelector(`.nav-item[data-tab="${t}"]`).click();
    await changed;
    await new Promise((resolve) => requestAnimationFrame(resolve));
    const banner = document.getElementById("connBanner");
    return { banner: banner.hidden ? "" : banner.textContent.trim(), text: document.querySelector(r)?.textContent?.trim() ?? null };
  }, [tab, read]);
}

/** The hub connection drops and comes back, but its state report doesn't (yet). */
async function staleHub() {
  await control("silence", { cmd: "connect.statedigest?get", on: true });
  assert.equal((await gatewayState()).state.activity.fresh, true);
  await control("drop", {});
  await waitFor(async () => {
    const { state } = await gatewayState();
    return state.hub.connection === "online" && !state.activity.fresh;
  }, { timeout: 8000, what: "hub online, state not fresh" });
}

/* -- 1. PowerOff and releases while ordinary commands wait -------------------------------------- */

test("the web app's Turn off reaches the hub while ordinary commands wait for answers; a release does too", async () => {
  await startOnHub(SMART_TV);
  let slow = false;
  // Ordinary taps get no answer while `slow`: the gateway never sees them.
  const { context, page, rec } = await openGateway(browser, {
    hash: `#devices/${LG_TV}`, holdBack: (f) => slow && f.op === "command.send",
  });
  await page.waitForSelector(".pad");
  // A held key first.
  const box = await (await page.$('.pad [data-key="VolumeUp"]')).boundingBox();
  await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
  await page.mouse.down();
  await waitFor(async () => holdFrames(await hubFrames()).includes("press:VolumeUp"), { what: "hold press" });
  // Its hold.start answered too (until then it takes one of the control slots itself).
  await waitFor(() => page.evaluate(() => import("/js/gateway/runtime.js").then(({ gateway }) => gateway.pendingCount === 0)),
    { what: "hold.start answered" });
  slow = true;
  // Four taps fill this browser's maxInflight; the fifth is refused here, not sent.
  const fifth = await page.evaluate(async (device) => {
    const api = await import("/js/api.js");
    window.__taps = Array.from({ length: 4 }, () => api.irSend({ deviceId: device, command: "Mute" })
      .then(() => ({ ok: true }), (e) => e.data));
    return api.irSend({ deviceId: device, command: "Mute" }).then(() => ({ ok: true }), (e) => e.data);
  }, LG_TV);
  assert.equal(fifth.code, "busy");
  assert.equal(fifth.reason, "client_limit");
  assert.equal(fifth.outcome, "not_sent");
  await waitFor(() => rec.heldBack.length === 4, { what: "four taps on the wire" });
  // Letting go: the release still goes out and reaches the hub.
  await page.mouse.up();
  await waitFor(async () => holdFrames(await hubFrames()).includes("release:VolumeUp"), { what: "release under pressure" });

  // The web app's own Turn off, on the Activities tab.
  await go(page, "#activities");
  await page.waitForSelector('.run-card [data-act="off"]');
  await page.click('.run-card [data-act="off"]');
  await waitFor(async () => (await hubFrames((f) => f.cmd === "harmony.engine?startactivity"))
    .some((f) => String(f.params.activityId) === "-1"), { what: "PowerOff at the hub" });
  const off = rec.sent.find((f) => f.op === "activity.start");
  assert.equal(off.activityId, "-1");
  await waitFor(() => rec.received.some((f) => f.type === "ack" && f.id === off.id && f.ok), { what: "PowerOff answered" });
  await page.waitForSelector(".run-card", { state: "detached" });
  assert.equal(await page.$(".snackbar.is-error"), null, "no error shown for the PowerOff");
  // Ordinary room is still full: another tap is refused, not sent.
  const again = await page.evaluate(async (device) => {
    const api = await import("/js/api.js");
    return api.irSend({ deviceId: device, command: "Mute" }).then(() => ({ ok: true }), (e) => e.data);
  }, LG_TV);
  assert.equal(again.code, "busy");
  // (Frames kept back by the test don't show as sent at the gateway end.)
  assert.equal(rec.heldBack.length, 4, "refused taps were never sent");
  // The only command.send that reached the gateway is the held key's own tap, before the hold.
  assert.deepEqual(rec.sent.filter((f) => f.op === "command.send").map((f) => f.command), ["VolumeUp"]);
  assert.equal((await hubFrames((f) => holdFrames([f]).includes("pressrelease:Mute"))).length, 0);
  assert.equal((await hubFrames((f) => f.cmd === "harmony.engine?startactivity")).length, 1, "PowerOff sent once");
  assert.deepEqual(pageErrors(rec), []);
  await context.close();
});

/* -- 2. a reconnected hub without a fresh report -------------------------------------------------- */

test("a reconnected hub without a fresh report: last known state, said so in every view and in a new page's hello", async () => {
  await startOnHub(SMART_TV);
  const { context, page, rec } = await openGateway(browser, { hash: "#activities" });
  await page.waitForSelector(".run-card-name");
  assert.equal(await bannerText(page), "");
  assert.match(await text(page, ".m-title-sub"), /Hub · connected/);
  const requests = appRequests(rec).length;

  await staleHub();
  await waitFor(async () => (await bannerText(page)) === SYNCING, { what: "syncing banner" });
  // The last known activity stays (no invented "everything off"), labelled as such.
  assert.equal(await text(page, ".run-card-name"), "Smart TV");
  assert.match(await text(page, ".act-note"), /last known state/);
  assert.doesNotMatch(await text(page, ".m-title-sub"), /connected/);
  assert.deepEqual(await modelOf(page).then(({ currentId, confirmedId, reachable, hubConnected, stateFresh }) =>
    ({ currentId, confirmedId, reachable, hubConnected, stateFresh })),
  { currentId: SMART_TV, confirmedId: "", reachable: false, hubConnected: true, stateFresh: false });
  await shot(page, "syncing-activities");
  // The first frame of a view shown again says the same.
  const remote = await switchAndRead(page, "remote", ".remote-name");
  assert.equal(remote.banner, SYNCING);
  assert.match(remote.text, /Smart TV/);
  await shot(page, "syncing-remote");
  const settings = await switchAndRead(page, "settings", "#gatewaySettingsRoot .m-row");
  assert.match(settings.text, /waiting for its current state/);
  const back = await switchAndRead(page, "activities", ".act-note");
  assert.equal(back.banner, SYNCING);
  assert.match(back.text, /last known state/);

  // A page opened now gets the stale snapshot in its hello: the same, not live.
  const other = await openGateway(browser, { hash: "#activities" });
  const hello = other.rec.received.find((f) => f.type === "hello");
  assert.equal(hello.state.activity.fresh, false);
  assert.equal(hello.state.hub.connection, "online");
  await waitFor(async () => (await bannerText(other.page)) === SYNCING, { what: "syncing banner on the new page" });
  assert.match(await text(other.page, ".act-note"), /last known state/);
  await other.context.close();

  // The hub reports (the physical remote started Music): current again, everywhere.
  await startOnHub(MUSIC);
  await waitFor(async () => (await bannerText(page)) === "", { what: "banner gone" });
  assert.equal(await text(page, ".run-card-name"), "Music");
  assert.equal(await page.$(".act-note"), null);
  assert.match(await text(page, ".m-title-sub"), /Hub · connected/);
  assert.equal((await modelOf(page)).confirmedId, MUSIC);
  const first = await switchAndRead(page, "remote", ".remote-name");
  assert.equal(first.banner, "");
  assert.match(first.text, /Music/);

  // Stale again: the web app's power key (Remote) still turns everything off.
  await staleHub();
  await waitFor(async () => (await bannerText(page)) === SYNCING, { what: "syncing banner again" });
  await page.click('.remote-head [data-act="poweroff"]');
  await waitFor(async () => (await hubFrames((f) => f.cmd === "harmony.engine?startactivity"))
    .some((f) => String(f.params.activityId) === "-1"), { what: "PowerOff at the hub while synchronizing" });
  await page.waitForSelector(".off-title");
  await waitFor(async () => (await bannerText(page)) === "", { what: "the PowerOff's report makes the state current" });
  assert.equal(appRequests(rec).length, requests, "no HTTP request: nothing polls the hub");
  assert.equal(rec.sent.filter((f) => f.op === "state.get").length, 0, "no state reads either");
  assert.deepEqual(pageErrors(rec), []);
  await context.close();
});

/* -- 3. a restarted gateway without its catalog -------------------------------------------------- */

async function viewChanges(page, tabs) {
  await go(page, `#${tabs.at(-1)}`); // the tab bar shows on the tabs, not on a device page
  // Only the changes below are timed: a measure of an earlier navigation can still be
  // recorded after this point (it is taken at that navigation's next frame).
  const since = await page.evaluate(() => {
    performance.clearMeasures("melodious:view");
    return performance.now();
  });
  const seen = {};
  for (const tab of tabs) {
    await page.click(`.nav-item[data-tab="${tab}"]`);
    await page.waitForFunction((t) => document.body.dataset.route === t, tab);
    await page.waitForTimeout(40);
    seen[tab] = await page.evaluate(() => ({
      starts: document.querySelectorAll("#main .view.active [data-start], #main .view.active .act-row, #main .view.active .run-card").length,
      pads: document.querySelectorAll("#main .view.active .pad").length,
      deviceRows: document.querySelectorAll('#main .view.active a.m-row[href^="#devices/"]').length,
      icons: document.querySelectorAll("img.m-tile-img").length,
      spinner: Boolean(document.querySelector("#main .view.active .m-spinner, #main .view.active .m-center")),
      text: document.querySelector("#main .view.active")?.textContent.replace(/\s+/g, " ").trim().slice(0, 160),
    }));
  }
  await page.waitForTimeout(100);
  const entries = await page.evaluate(() => performance.getEntriesByName("melodious:view")
    .map((m) => ({ name: m.detail?.name, seq: m.detail?.seq, start: m.startTime, ms: m.duration })));
  const timed = entries.filter((e) => e.start >= since);
  assert.equal(timed.length, tabs.length, `one measure per timed view change: ${JSON.stringify(entries)}`);
  return { seen, entries, ms: timed.map((e) => e.ms) };
}

test("a restarted gateway without its catalog yet: every view loads, no old control remains; its catalog restores them", async () => {
  // The old gateway's catalog moved on (Smart TV got its own icon, a setup change).
  await control("images", { icon: { activityId: SMART_TV, name: "smart_tv", rgb: [30, 140, 220] } });
  await waitFor(async () => (await (await fetch(`${GATEWAY}/api/catalog`)).json())
    .activities.some((a) => a.image === "smart_tv"), { what: "icon in the catalog" });
  await startOnHub(SMART_TV);
  const { context, page, rec } = await openGateway(browser, { hash: "#activities" });
  await page.waitForSelector(".run-card .m-tile img.m-tile-img");
  const oldIcon = await page.getAttribute(".run-card img.m-tile-img", "src");
  const before = await modelOf(page);
  assert.ok(before.catalogVersion > 1, `old catalog version ${before.catalogVersion}`);
  await go(page, `#devices/${LG_TV}`);
  await page.waitForSelector(".pad");
  const requests = appRequests(rec).length;

  await control("config-gate", { hold: true });
  await control("restart-gateway", {});
  await waitFor(() => rec.received.filter((f) => f.type === "hello").length === 2, { timeout: 8000, what: "second hello" });
  const hello = rec.received.filter((f) => f.type === "hello")[1];
  assert.equal(hello.catalog, null);
  assert.equal(hello.state.config.status, "loading");
  await page.waitForSelector(".pad", { state: "detached" });
  // The device page's bar keeps neither the old device's name nor its actions (power, settings, menu).
  assert.equal(await text(page, "#appbarTitle"), "Device");
  assert.equal(await page.$("#appbarActions a, #appbarActions button"), null);
  const loading = await modelOf(page);
  assert.deepEqual([loading.configLoaded, loading.catalogVersion, loading.activities, loading.devices], [false, null, 0, 0]);
  await shot(page, "restart-loading-device");

  // Navigating while it loads: immediate, a loading page everywhere, nothing of the old catalog, no fetch.
  const during = await viewChanges(page, ["remote", "activities", "devices", "settings", "remote", "activities"]);
  for (const [tab, seen] of Object.entries(during.seen)) {
    assert.equal(seen.starts + seen.pads + seen.deviceRows + seen.icons, 0, `${tab}: old controls ${JSON.stringify(seen)}`);
    if (tab !== "settings") assert.ok(seen.spinner, `${tab}: loading page`);
  }
  assert.match(during.seen.settings.text, /Loading…/);
  await go(page, "#remote");
  await shot(page, "restart-loading-remote");
  assert.equal(appRequests(rec).length, requests, "no HTTP request while loading");
  assert.equal(rec.sent.filter((f) => f.op !== "state.get").length, 0, "no operation sent");

  // The new gateway's catalog: numbering began again; the views come back from it, with its icon generation.
  await control("config-gate", { hold: false });
  await page.waitForSelector(".remote-name, .off-title", { timeout: 8000 });
  const after = await modelOf(page);
  assert.ok(after.catalogVersion < before.catalogVersion, `catalog numbering began again: ${before.catalogVersion} -> ${after.catalogVersion}`);
  assert.equal(after.currentId, SMART_TV);
  assert.equal(after.confirmedId, SMART_TV);
  await go(page, "#activities");
  await page.waitForSelector(".run-card .m-tile img.m-tile-img");
  const newIcon = await page.getAttribute(".run-card img.m-tile-img", "src");
  assert.notEqual(newIcon, oldIcon, "the icon comes from the new gateway's image generation");
  await go(page, `#devices/${LG_TV}`);
  await page.waitForSelector("#view-devices .pad");
  assert.equal(await text(page, "#appbarTitle"), "LG TV");
  assert.ok(await page.$('#appbarActions [data-act="device-power"]'));
  await page.click('#view-devices .pad [data-key="Select"]');
  await waitFor(async () => holdFrames(await hubFrames()).includes("pressrelease:OK"), { what: "a key from the new catalog" });
  writeResult(`resync-loading-navigation-${ENGINE}`, { engine: `${ENGINE} ${browser.version()}`, entries: during.entries, viewToFrameMs: during.ms,
    max: Math.max(...during.ms), p95: percentile(during.ms, 95) });
  assert.ok(percentile(during.ms, 95) < 100, `view to frame while loading ${JSON.stringify(during.ms)}`);
  if (ENGINE === "chromium") assert.ok(Math.max(...during.ms) < 100, `view to frame while loading ${JSON.stringify(during.ms)}`);
  assert.deepEqual(pageErrors(rec).filter((e) => !/^WebSocket connection to '[^']*\/ws' failed/.test(e)), []);
  await context.close();
});

test("a restarted gateway that can't load the hub's setup shows the web app's error page, not the old controls", async () => {
  const { context, page, rec } = await openGateway(browser, { hash: `#devices/${LG_TV}` });
  await page.waitForSelector(".pad");
  await control("config-gate", { status: 500 });
  await control("restart-gateway", {});
  await page.waitForSelector("text=Couldn't load the hub's devices", { timeout: 8000 });
  assert.equal(await page.$(".pad"), null);
  assert.equal(await text(page, "#appbarTitle"), "Device");
  assert.equal(await page.$("#appbarActions a, #appbarActions button"), null);
  await shot(page, "restart-config-error-device");
  await go(page, "#remote");
  await page.waitForSelector("#view-remote .m-empty-title");
  assert.equal(await text(page, "#view-remote .m-empty-title"), "Can't reach your hub");
  assert.equal(await page.$("#view-remote [data-start], #view-remote .remote-name"), null);
  await shot(page, "restart-config-error-remote");
  await go(page, "#activities");
  await page.waitForSelector("#view-activities-home .m-empty-title");
  assert.equal(await page.$("#view-activities-home .act-row, #view-activities-home .run-card"), null);
  assert.equal((await modelOf(page)).devices, 0);
  // Some time later it is still an error, never the old controls.
  await sleep(2500);
  assert.equal(await page.$("#view-activities-home .act-row"), null);
  // "Try again" once the hub answers: the new catalog comes over the socket.
  await control("config-gate", { status: 200 });
  await page.click('#view-activities-home [data-act="retry"]');
  await page.waitForSelector("#view-activities-home .act-row", { timeout: 8000 });
  assert.ok((await modelOf(page)).devices > 0);
  assert.equal(rec.sent.filter((f) => f.op === "config.reload").length <= 1, true);
  await context.close();
});
