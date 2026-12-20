// Home Assistant live state in a real browser: the gateway reads the hub's
// /api/ha-state for every page and the web app's own views show it
// (development only).
//
// BROWSER=chromium (default) or webkit.

import assert from "node:assert/strict";
import test from "node:test";
import { chromium, webkit } from "playwright";
import { GATEWAY, control, go, openGateway, resetHub, simFixture, waitFor } from "./lib.mjs";

const ENGINE = process.env.BROWSER ?? "chromium";
const HA_TV = "70000180";
const KEY = "media_player.living_room_tv";
let browser;

test.before(async () => {
  browser = await { chromium, webkit }[ENGINE].launch();
});
test.after(async () => {
  await browser?.close();
  await control("ha-state", { states: [], api: true });
  await resetHub();
});
test.afterEach(async () => {
  for (const context of browser.contexts()) await context.close();
});
test.beforeEach(async () => {
  await resetHub();
});

async function haHub() {
  const config = simFixture();
  config.deviceList.DevicesWithFeatures.push({
    Device: { "Id-": Number(HA_TV), Name: "Living room TV", Manufacturer: "Home Assistant", Model: "media_player",
      DeviceTypeDisplayName: "Television", Transport: 64, AutoDetectedDevice: { Id: `melodious-ha-${HA_TV}` },
      Tokens: { Parameters: [{ Key: "{d}", Value: KEY }] } },
    Commands: [{ Name: "PowerOn", FunctionGroupId: 0, IsLearned: false }, { Name: "PowerOff", FunctionGroupId: 0, IsLearned: false }],
  });
  config.revision = "ha-state";
  await control("config", { config });
  await waitFor(async () => (await (await fetch(`${GATEWAY}/api/catalog`)).json()).revision === "ha-state");
}

const pageText = (page) => page.textContent("#main");

test("a Home Assistant device shows its live state, and a stale one shows State unknown", async () => {
  await haHub();
  await control("ha-state", { states: [{ key: KEY, available: true, power: "on", source: "HDMI 1", volume: 0.35 }] });
  const { page, rec } = await openGateway(browser, { hash: "#devices" });
  await page.waitForSelector("#deviceRows");
  await go(page, `#devices/${HA_TV}`);
  await page.waitForFunction(() => /HDMI 1/.test(document.querySelector("#main")?.textContent ?? ""));
  assert.ok(!(await pageText(page)).includes("State unknown"));
  // The page never learns Home Assistant's own key.
  const seen = JSON.stringify(rec.received);
  assert.ok(!seen.includes(KEY), "no Home Assistant key reaches the page");
  // Home Assistant stops pushing: the hub marks the state stale.
  await control("ha-state", { states: [{ key: KEY, available: true, power: "on", source: "HDMI 1" }], stale: true });
  await page.waitForFunction(() => /State unknown/.test(document.querySelector("#main")?.textContent ?? ""));
  // A fresh push brings it back without a reload.
  await control("ha-state", { states: [{ key: KEY, available: true, power: "off" }] });
  await page.waitForFunction(() => !/State unknown/.test(document.querySelector("#main")?.textContent ?? ""));
  assert.deepEqual(rec.errors.filter((e) => !/Failed to load resource/.test(e)), []);
});

test("a hub without live state keeps State unknown", async () => {
  await haHub();
  await control("ha-state", { api: false });
  const { page } = await openGateway(browser, { hash: `#devices/${HA_TV}` });
  await page.waitForFunction(() => /State unknown/.test(document.querySelector("#main")?.textContent ?? ""));
});
