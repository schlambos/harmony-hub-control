// Activity icons (upstream PR #237's remote images) through the gateway, in a
// real browser against the gateway and the local fake hub. Development only.
//
// BROWSER=chromium (default) or webkit. Results go to RESULTS.

import assert from "node:assert/strict";
import test from "node:test";
import { chromium, webkit } from "playwright";
import {
  GATEWAY, MUSIC, SHIELD, SMART_TV,
  control, gatewayState, go, holdFrames, hubFrames, median, openGateway, reconnectHub, resetHub, simFixture, sleep,
  waitFor, writeResult,
} from "./lib.mjs";

const ENGINE = process.env.BROWSER ?? "chromium";
const RED = [200, 60, 40];
const GREEN = [40, 160, 60];
const BLUE = [20, 90, 220];
let browser;
let serial = 0;
const fresh = (label) => `t${Date.now().toString(36)}_${label}${serial++}`;

test.before(async () => {
  browser = await { chromium, webkit }[ENGINE].launch();
});
test.after(async () => {
  await browser?.close();
  await resetHub();
  await reconnectHub();
});
test.afterEach(async () => {
  // A failed test must not leave a page open that keeps asking for images.
  for (const context of browser.contexts()) await context.close();
});
test.beforeEach(async () => {
  await resetHub();
  await reconnectHub();
  await control("reset", {});
});

const offImg = (id) => `#view-remote .off-card[data-start="${id}"] .m-tile > img.m-tile-img`;
const offTile = (id) => `#view-remote .off-card[data-start="${id}"] .m-tile`;
const rowImg = (id) => `#view-activities-home .act-row:has([data-menu-for="${id}"]) .m-tile > img.m-tile-img`;
const runImg = "#view-activities-home .run-card .m-tile > img.m-tile-img";
const sheetImg = (id) => `.sheet-row[data-switch="${id}"] .m-tile > img.m-tile-img`;

async function setIcon(id, rgb, name = fresh("icon")) {
  await control("images", { icon: { activityId: id, name, rgb } });
  await waitFor(async () => {
    const catalog = await (await fetch(`${GATEWAY}/api/catalog`)).json();
    return catalog.activities.find((a) => a.id === id)?.image === name;
  }, { what: `icon ${name} in the catalog` });
  return name;
}

/** The colour in the middle of a loaded tile image, or null when there is none. */
async function colourOf(page, selector, { timeout = 5000 } = {}) {
  await page.waitForFunction((s) => {
    const img = document.querySelector(s);
    return img && img.complete && img.naturalWidth > 0;
  }, selector, { timeout });
  return page.evaluate((s) => {
    const img = document.querySelector(s);
    const canvas = document.createElement("canvas");
    canvas.width = img.naturalWidth;
    canvas.height = img.naturalHeight;
    const g = canvas.getContext("2d");
    g.drawImage(img, 0, 0);
    return [...g.getImageData(img.naturalWidth >> 1, img.naturalHeight >> 1, 1, 1).data.slice(0, 3)];
  }, selector);
}

const near = (a, b) => a && b && a.every((v, i) => Math.abs(v - b[i]) <= 4);

async function waitColour(page, selector, rgb, what, timeout = 8000) {
  await waitFor(async () => near(await colourOf(page, selector, { timeout: 1000 }).catch(() => null), rgb), { timeout, what });
}

async function box(page, selector) {
  return page.$eval(selector, (el) => {
    const r = el.getBoundingClientRect();
    const cs = getComputedStyle(el);
    const px = (v) => Math.round(v * 10) / 10;
    return { w: px(r.width), h: px(r.height), x: px(r.x), y: px(r.y), radius: cs.borderRadius, background: cs.backgroundColor };
  });
}

async function hasSymbolOnly(page, tileSelector) {
  return page.$eval(tileSelector, (el) => !el.querySelector("img") && Boolean(el.querySelector("svg"))
    && !el.classList.contains("m-tile--image"));
}

test("an activity's own icon shows in every activity tile, over the original tile", async () => {
  const red = await setIcon(SMART_TV, RED);
  const green = await setIcon(MUSIC, GREEN);
  const { context, page, rec } = await openGateway(browser, { hash: "#remote" });
  await waitColour(page, offImg(SMART_TV), RED, "Remote off card, Smart TV");
  await waitColour(page, offImg(MUSIC), GREEN, "Remote off card, Music");
  // Activities without an icon keep their symbol; tiles keep size, place and rounding.
  assert.ok(await hasSymbolOnly(page, offTile(SHIELD)));
  const withImage = await box(page, offTile(SMART_TV));
  const plain = await box(page, offTile(SHIELD));
  assert.equal(withImage.w, plain.w);
  assert.equal(withImage.h, plain.h);
  assert.equal(withImage.x, plain.x);
  assert.equal(withImage.radius, plain.radius);
  const imgBox = await box(page, offImg(SMART_TV));
  // The image covers the tile (WebKit places it to 1/64 px: compare to a quarter pixel).
  const covers = [imgBox.w, imgBox.h, imgBox.x, imgBox.y].map((v, i) => Math.abs(v - [withImage.w, withImage.h, withImage.x, withImage.y][i]));
  assert.ok(covers.every((d) => d <= 0.25), `image box ${JSON.stringify(imgBox)} vs tile ${JSON.stringify(withImage)}`);
  // The symbol stays underneath (shown while loading, and if the image goes).
  assert.ok(await page.$eval(offTile(SMART_TV), (el) => Boolean(el.querySelector("svg"))));

  await go(page, "#activities");
  await waitColour(page, rowImg(SMART_TV), RED, "Activities row, Smart TV");
  await waitColour(page, rowImg(MUSIC), GREEN, "Activities row, Music");
  await control("state", { activityId: MUSIC, activityStatus: 2 });
  await page.waitForSelector(".run-card");
  await waitColour(page, runImg, GREEN, "running card, Music");
  await waitColour(page, rowImg(SMART_TV), RED, "Activities row, Smart TV, with Music running");

  await go(page, "#remote");
  await page.click('[data-act="switch"]');
  await page.waitForSelector(".sheet-row[data-switch]");
  await waitColour(page, sheetImg(SMART_TV), RED, "switcher, Smart TV");
  await waitColour(page, sheetImg(MUSIC), GREEN, "switcher, Music");
  assert.ok(await page.$eval(`.sheet-row[data-switch="${MUSIC}"]`, (el) => el.classList.contains("is-selected")));
  assert.equal(await page.$(`.sheet-row[data-switch="-1"] img`), null);
  // Choosing from the switcher still works with images on the rows.
  await page.click(`.sheet-row[data-switch="${SMART_TV}"]`);
  await waitFor(() => rec.sent.some((f) => f.op === "activity.start" && f.activityId === SMART_TV), { what: "switch sent" });

  const urls = new Set(rec.requests.filter((u) => u.includes(`/${red}.png`) || u.includes(`/${green}.png`)));
  assert.equal(urls.size, 2, [...urls].join(" "));
  // The sim fixture's own Logitech icons (not stored on this hub) are asked for once each as well.
  const requests = (await control("stats")).imageRequests;
  assert.deepEqual(requests.filter((n) => n === red || n === green).sort(), [red, green].sort());
  assert.equal(requests.length, new Set(requests).size, "no image asked for twice");
  // The sim fixture's Logitech icons aren't on this hub: the browser notes their 404s.
  assert.deepEqual(rec.errors.filter((e) => !/Failed to load resource/.test(e)), []);
  await context.close();
});

test("many browsers and repeated views share one fetch per image and add no hub connection", async () => {
  const red = await setIcon(SMART_TV, RED);
  const before = await control("stats");
  const imageRequestsBefore = (await gatewayState()).gateway.images.requests;
  const pages = [];
  for (let i = 0; i < 3; i += 1) pages.push(await openGateway(browser, { hash: "#remote" }));
  for (const { page } of pages) await waitColour(page, offImg(SMART_TV), RED, "first view");
  for (let round = 0; round < 4; round += 1) {
    for (const { page } of pages) {
      await go(page, "#activities");
      await page.waitForSelector(rowImg(SMART_TV));
      await go(page, "#devices");
      await go(page, "#remote");
      await page.waitForSelector(offImg(SMART_TV));
    }
  }
  const after = await control("stats");
  assert.deepEqual(after.imageRequests.filter((n) => n === red), [red], "one upstream fetch for all browsers");
  assert.equal(after.hubConnections, before.hubConnections, "no hub connection added");
  for (const { rec } of pages) assert.equal(rec.sockets.length, 1, "one gateway socket per browser");
  // What reached the gateway (a browser's memory cache answers the re-drawn tiles).
  const stats = (await gatewayState()).gateway.images;
  const names = (await (await fetch(`${GATEWAY}/api/catalog`)).json()).activities.filter((a) => a.image).length;
  const served = stats.requests - imageRequestsBefore;
  // At most one request per browser and image (later tiles come from the browser's cache).
  assert.ok(served <= pages.length * names, `gateway image requests: ${served} for ${names} images`);
  writeResult(`images-sharing-${ENGINE}`, { browsers: pages.length, views: pages.length * 4 * 3, hubImageRequests: 1,
    gatewayImages: stats });
  for (const { context } of pages) await context.close();
});

const FAILURES = [
  ["image missing on the hub", { answers: (n) => ({ [n]: { status: 404, contentType: "text/plain", body: "That picture isn't saved on this hub." } }) }, "missing"],
  ["hub software without the image API", { api: false }, "unsupported"],
  ["hub without /api/version", { api: false, versionRoute: false }, "unsupported"],
  ["hub refuses the sign-in", { auth: ["someone", "else"] }, "auth_failed"],
  ["hub web API unreachable", { httpDown: true }, "unreachable"],
  ["corrupt PNG", { answers: (n) => ({ [n]: { status: 200, contentType: "image/png", body: "\u0089PNG\r\n\u001a\nnot really" } }) }, "invalid"],
  ["HTML login page", { answers: (n) => ({ [n]: { status: 200, contentType: "text/html", body: "<html><form>Sign in</form></html>" } }) }, "invalid"],
  ["oversized PNG", { answers: (n) => ({ [n]: { status: 200, contentType: "image/png", body: "A", repeat: 600000 } }) }, "invalid"],
];

test("every way an image can fail leaves the original symbol and working controls", async () => {
  const results = [];
  for (const [label, setup, expected] of FAILURES) {
    await resetHub();
    const name = await setIcon(SMART_TV, RED);
    const { answers, ...rest } = setup;
    await control("images", { ...rest, ...(answers ? { answers: answers(name) } : {}) });
    await reconnectHub();
    await control("reset", {});
    const gatewayBefore = (await control("stats")).gatewayImages.requests;
    const { context, page, rec } = await openGateway(browser, { hash: "#remote" });
    await sleep(600);
    for (let i = 0; i < 3; i += 1) {
      await go(page, "#activities");
      await go(page, "#remote");
    }
    await page.waitForSelector(offTile(SMART_TV));
    assert.ok(await hasSymbolOnly(page, offTile(SMART_TV)), `${label}: symbol only`);
    const tile = await box(page, offTile(SMART_TV));
    const plain = await box(page, offTile(SHIELD));
    assert.equal(tile.w, plain.w, label);
    assert.equal(tile.h, plain.h, label);
    const stats = await control("stats");
    const pageRequests = stats.gatewayImages.requests - gatewayBefore;
    const names = (await (await fetch(`${GATEWAY}/api/catalog`)).json()).activities.filter((a) => a.image).length;
    assert.ok(pageRequests <= names, `${label}: ${pageRequests} gateway image requests for ${names} images`);
    const forName = stats.imageRequests.filter((n) => n === name).length;
    assert.ok(forName <= 1, `${label}: ${forName} hub requests for the icon`);
    const { state, gateway } = await gatewayState();
    if (expected !== "missing" && expected !== "invalid") assert.equal(state.images.status, expected, label);
    assert.equal(state.hub.connection, "online", `${label}: the hub stays online`);
    // The card still starts the activity.
    await page.click(`.off-card[data-start="${SMART_TV}"]`);
    await waitFor(async () => (await hubFrames((f) => f.cmd === "harmony.engine?startactivity")).length === 1,
      { what: `${label}: start sent` });
    assert.deepEqual(rec.errors.filter((e) => !/Failed to load resource/.test(e)), [], label);
    results.push({ label, expected, status: state.images.status, pageImageRequests: pageRequests,
      hubImageRequests: forName, hubVersionRequests: stats.versionRequests,
      refused: gateway.images.refused });
    await context.close();
    await control("images", { reset: true });
    await control("state", { activityId: "-1", activityStatus: 0 });
  }
  // An ImageKey that isn't the documented format is never asked for at all.
  await resetHub();
  const config = simFixture();
  const activities = config.activityList.Activities;
  activities.find((a) => String(a["Id-"]) === SMART_TV).ImageKey = "https://images.example/Activity/x.png";
  activities.find((a) => String(a["Id-"]) === MUSIC).ImageKey = "Activity/../../api/activity-config.png";
  activities.find((a) => String(a["Id-"]) === SHIELD).ImageKey = "Activity/x_small.png";
  for (const a of activities) if (![SMART_TV, MUSIC, SHIELD].includes(String(a["Id-"]))) delete a.ImageKey;
  config.revision = "hostile-image-keys";
  await control("config", { config });
  await waitFor(async () => (await (await fetch(`${GATEWAY}/api/catalog`)).json()).revision === "hostile-image-keys");
  await control("reset", {});
  await control("images", { reset: true });
  const { context, page, rec } = await openGateway(browser, { hash: "#remote" });
  await sleep(400);
  for (const id of [SMART_TV, MUSIC, SHIELD]) assert.ok(await hasSymbolOnly(page, offTile(id)), id);
  const elsewhere = rec.requests.filter((u) => /^(https?|wss?):/.test(u) && !u.startsWith(GATEWAY));
  assert.deepEqual(elsewhere, [], "no request leaves the gateway origin");
  assert.equal(rec.requests.filter((u) => u.includes("/activity-images/")).length, 0);
  assert.deepEqual((await control("stats")).imageRequests, []);
  results.push({ label: "ImageKey not in the documented format", pageImageRequests: 0, hubImageRequests: 0 });
  await context.close();
  writeResult(`images-failures-${ENGINE}`, results);
});

test("replaced, re-stored, removed and reconnected icons update every browser in place", async () => {
  const name = await setIcon(SMART_TV, RED);
  const a = await openGateway(browser, { hash: "#remote" });
  const b = await openGateway(browser, { hash: "#remote" });
  for (const { page } of [a, b]) {
    await waitColour(page, offImg(SMART_TV), RED, "first icon");
    await page.$eval(`.off-card[data-start="${SMART_TV}"]`, (el) => { el.dataset.testMark = "kept"; });
  }
  // The same name gets other content (an image sync): contentVersion moves, every browser follows,
  // and only the image changes (the card is the same element).
  await control("images", { store: { [name]: { rgb: BLUE } } });
  for (const { page } of [a, b]) {
    await waitColour(page, offImg(SMART_TV), BLUE, "same name, new content");
    assert.equal(await page.$eval(`.off-card[data-start="${SMART_TV}"]`, (el) => el.dataset.testMark), "kept");
  }
  // A new icon (the editor's save: new name, configVersion and contentVersion move).
  await setIcon(SMART_TV, GREEN);
  for (const { page } of [a, b]) await waitColour(page, offImg(SMART_TV), GREEN, "replaced icon");
  // Removed: the symbol again.
  await control("images", { icon: { activityId: SMART_TV, name: null } });
  for (const { page } of [a, b]) {
    await page.waitForFunction((s) => !document.querySelector(s), offImg(SMART_TV));
    assert.ok(await hasSymbolOnly(page, offTile(SMART_TV)));
  }
  // Back, then the hub connection drops and returns: a new generation, the image is fetched again.
  const again = await setIcon(SMART_TV, RED);
  for (const { page } of [a, b]) await waitColour(page, offImg(SMART_TV), RED, "icon again");
  const srcBefore = await a.page.$eval(offImg(SMART_TV), (img) => img.getAttribute("src"));
  await reconnectHub();
  for (const { page } of [a, b]) {
    await page.waitForFunction(([s, old]) => document.querySelector(s)?.getAttribute("src") !== old, [offImg(SMART_TV), srcBefore]);
    await waitColour(page, offImg(SMART_TV), RED, "after reconnect");
  }
  assert.ok((await control("stats")).imageRequests.filter((n) => n === again).length === 2);

  // A slow answer for an older version doesn't overwrite a newer image.
  await control("images", { delayMs: 1500 });
  await control("images", { store: { [again]: { rgb: GREEN } } });
  await sleep(300); // the browsers ask for the green one; the hub is slow
  await control("images", { delayMs: 0, store: { [again]: { rgb: BLUE } } });
  for (const { page } of [a, b]) await waitColour(page, offImg(SMART_TV), BLUE, "newest image");
  await sleep(1800); // the slow answers arrive
  for (const { page } of [a, b]) assert.ok(near(await colourOf(page, offImg(SMART_TV)), BLUE), "still the newest");
  for (const { context } of [a, b]) await context.close();
});

test("views switch at once while images are slow; tiles don't move when they arrive", async () => {
  await control("images", { delayMs: 3000 });
  await setIcon(SMART_TV, RED);
  await setIcon(MUSIC, GREEN);
  const { context, page, rec } = await openGateway(browser, { hash: "#remote" });
  const inCard = () => page.$eval(`.off-card[data-start="${SMART_TV}"]`, (card) => {
    const tile = card.querySelector(".m-tile").getBoundingClientRect();
    const c = card.getBoundingClientRect();
    const name = card.querySelector(".off-card-name").getBoundingClientRect();
    const r = (v) => Math.round(v * 10) / 10;
    return { tile: [r(tile.x - c.x), r(tile.y - c.y), r(tile.width), r(tile.height)], card: [r(c.width), r(c.height)],
      name: [r(name.x - c.x), r(name.y - c.y)], radius: getComputedStyle(card.querySelector(".m-tile")).borderRadius };
  });
  const before = await inCard();
  assert.ok(await page.$eval(offImg(SMART_TV), (img) => !img.complete || img.naturalWidth === 0), "still loading");
  await page.evaluate(() => performance.clearMeasures("melodious:view"));
  for (let i = 0; i < 4; i += 1) {
    for (const tab of ["activities", "devices", "remote"]) {
      await page.click(`.nav-item[data-tab="${tab}"]`);
      await page.waitForFunction((t) => document.body.dataset.route === t, tab);
    }
  }
  const views = await page.evaluate(() => performance.getEntriesByName("melodious:view").map((m) => m.duration));
  await waitColour(page, offImg(SMART_TV), RED, "slow image", 20000);
  const after = await inCard();
  assert.deepEqual(after, before, "nothing in the card moved or changed size");
  const result = { engine: `${ENGINE} ${browser.version()}`, imageDelayMs: 3000, viewChanges: views.length,
    viewToFrameMs: { median: median(views), max: Math.max(...views) } };
  writeResult(`images-slow-navigation-${ENGINE}`, result);
  assert.ok(Math.max(...views) < 100, JSON.stringify(result));
  // The sim fixture's Logitech icons aren't on this hub: the browser notes their 404s.
  assert.deepEqual(rec.errors.filter((e) => !/Failed to load resource/.test(e)), []);
  await context.close();
});

test("an icon change during a held key doesn't interrupt the hold", async () => {
  const name = await setIcon(SMART_TV, RED);
  await control("state", { activityId: SMART_TV, activityStatus: 2 });
  const { context, page, rec } = await openGateway(browser, { hash: "#remote" });
  const keySelector = '#view-remote [data-key="ChannelUp"]:not([disabled])';
  await page.waitForSelector(keySelector);
  await control("reset", {});
  const handle = await page.$(keySelector);
  await handle.scrollIntoViewIfNeeded();
  const key = await handle.boundingBox();
  await page.mouse.move(key.x + key.width / 2, key.y + key.height / 2);
  await page.mouse.down();
  await waitFor(async () => holdFrames(await hubFrames()).some((f) => f.startsWith("press:")),
    { what: `press (sent: ${JSON.stringify(rec.sent.map((f) => f.op))})` }).catch(async (e) => {
    throw new Error(`${e.message}; frames ${JSON.stringify(await hubFrames())}; sent ${JSON.stringify(rec.sent)}`);
  });
  await control("images", { store: { [name]: { rgb: BLUE } } });
  await sleep(700);
  assert.ok(!holdFrames(await hubFrames()).some((f) => f.startsWith("release")), "still held");
  await page.mouse.up();
  await waitFor(async () => holdFrames(await hubFrames()).some((f) => f.startsWith("release:")), { what: "release" });
  const frames = holdFrames(await hubFrames());
  assert.equal(frames.filter((f) => f.startsWith("press:")).length, 1, "one hold press");
  assert.equal(frames.filter((f) => f.startsWith("pressrelease:")).length, 1, "and the one tap before it");
  assert.equal(frames.filter((f) => f.startsWith("release")).length, 1);
  await context.close();
});
