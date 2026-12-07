// Upstream PR compatibility in a real browser against the gateway and the
// local fake hub (development only):
// - #286: Device.Transport is a bitmask; labels and sendable commands;
// - #290: engine refusals, pairing hints and unknown outcomes as the web app shows them.
//
// BROWSER=chromium (default) or webkit.

import assert from "node:assert/strict";
import test from "node:test";
import { chromium, webkit } from "playwright";
import {
  GATEWAY, LG_TV, SMART_TV, control, go, hubFrames, openGateway, resetHub, simFixture, sleep, waitFor, writeResult,
} from "./lib.mjs";

const ENGINE = process.env.BROWSER ?? "chromium";
const SONY = "70000065";
const ROKU = "70000064";
const SHIELD_MIXED = "70000033";
const HA_LIGHT = "70000164";
let browser;

test.before(async () => {
  browser = await { chromium, webkit }[ENGINE].launch();
});
test.after(async () => {
  await browser?.close();
  await resetHub();
});
test.afterEach(async () => {
  for (const context of browser.contexts()) await context.close();
});
test.beforeEach(async () => {
  await resetHub();
});

function entry(id, name, transport, manufacturer, commands, auto) {
  return {
    Device: { "Id-": Number(id), Name: name, Manufacturer: manufacturer, Model: "Test", DeviceTypeDisplayName: "Television",
      Transport: transport, ...(auto ? { AutoDetectedDevice: { Id: auto } } : {}) },
    Commands: commands.map(([n, t]) => ({ Name: n, FunctionGroupId: 0, IsLearned: false, ...(t === undefined ? {} : { TransportType: t }) })),
  };
}

async function mixedTransportHub() {
  const config = simFixture();
  config.deviceList.DevicesWithFeatures.push(
    entry(SONY, "Sony Bravia", 65, "Sony", [["PowerOn", 64], ["InputHdmi1", 1], ["VolumeUp"]]),
    entry(ROKU, "Roku Ultra", 64, "Roku", [["Home", 64], ["Select", 64]]),
    entry(SHIELD_MIXED, "Shield Remote", 33, "NVIDIA", [["PowerToggle", 1], ["Home", 32], ["Select"]]),
    entry(HA_LIGHT, "Hall light", 64, "Home Assistant", [["On", 64], ["Off", 64]], `melodious-ha-${HA_LIGHT}`),
  );
  config.revision = "pr286-transports";
  await control("config", { config });
  await waitFor(async () => (await (await fetch(`${GATEWAY}/api/catalog`)).json()).revision === "pr286-transports");
}

const row = (page, name) => page.locator(".cmd-row", { has: page.locator(".cmd-name", { hasText: new RegExp(`^${name}$`) }) });

test("transport bitmasks: the web app's own badges, stock IP devices aren't Home Assistant", async () => {
  await mixedTransportHub();
  const { page, rec } = await openGateway(browser, { hash: "#devices" });
  await page.waitForSelector("#deviceRows");
  const badges = await page.$$eval("#deviceRows a.m-row", (rows) => Object.fromEntries(rows.map((r) => {
    const b = r.querySelector(".badge");
    return [r.getAttribute("href").slice("#devices/".length), [b?.textContent, b?.className]];
  })));
  assert.deepEqual(badges[SONY], ["Network", "badge badge-network"]);
  assert.deepEqual(badges[ROKU], ["Network", "badge badge-network"]);
  assert.deepEqual(badges[SHIELD_MIXED], ["Bluetooth", "badge badge-bluetooth"]);
  assert.deepEqual(badges[HA_LIGHT], ["Home Assistant", "badge badge-ha"]);
  assert.deepEqual(badges[LG_TV], ["IR", "badge"]);
  const flags = await page.evaluate(async (ids) => {
    const hub = await import("/js/state.js");
    return Object.fromEntries(ids.map((id) => {
      const d = hub.deviceById(id);
      return [id, { bits: d.transportBits, ha: d.isHa, network: d.isNetwork, bt: d.isBluetooth }];
    }));
  }, [SONY, ROKU, SHIELD_MIXED, HA_LIGHT, LG_TV]);
  assert.deepEqual(flags, {
    [SONY]: { bits: 65, ha: false, network: true, bt: false },
    [ROKU]: { bits: 64, ha: false, network: true, bt: false },
    [SHIELD_MIXED]: { bits: 33, ha: false, network: false, bt: true },
    [HA_LIGHT]: { bits: 64, ha: true, network: false, bt: false },
    [LG_TV]: { bits: 1, ha: false, network: false, bt: false },
  });
  // A Roku's page doesn't claim Home Assistant state.
  await go(page, `#devices/${ROKU}`);
  await page.waitForSelector(".pad, .cmd-list, #deviceStatus");
  assert.ok(!(await page.textContent("#main")).includes("State unknown"));
  assert.deepEqual(rec.errors.filter((e) => !/Failed to load resource/.test(e)), []);
});

test("a mixed IR and Bluetooth device keeps its IR commands; Bluetooth ones are refused, not sent", async () => {
  await mixedTransportHub();
  const { page, rec } = await openGateway(browser, { hash: `#devices/${SHIELD_MIXED}` });
  await page.waitForSelector("#deviceStatus");
  await page.click('[data-tab="commands"]');
  await row(page, "PowerToggle").click();
  await waitFor(async () => (await hubFrames((f) => f.cmd === "harmony.engine?holdaction")).length === 1, { what: "IR command" });
  const before = rec.sent.length;
  await row(page, "Home").click();
  await page.waitForSelector(".snackbar.is-error");
  assert.match(await page.textContent(".snackbar"), /Bluetooth devices can't be controlled through the web gateway yet/);
  await sleep(200);
  await row(page, "Select").click();
  await page.waitForFunction(() => /doesn't say whether this command goes over Bluetooth/.test(document.querySelector(".snackbar")?.textContent ?? ""));
  assert.equal(rec.sent.length, before, "refused in the page, nothing sent");
  assert.equal((await hubFrames((f) => f.cmd === "harmony.engine?holdaction")).length, 1);
  // Sony's 65: its IP and IR commands are both sent.
  await go(page, `#devices/${SONY}`);
  await page.waitForSelector("#deviceStatus");
  await page.click('[data-tab="commands"]');
  await row(page, "InputHdmi1").click();
  await row(page, "PowerOn").click();
  await waitFor(async () => (await hubFrames((f) => f.cmd === "harmony.engine?holdaction")).length === 3, { what: "Sony commands" });
});

test("send failures say what the engine said; pairing only on the documented evidence", async () => {
  const { page } = await openGateway(browser, { hash: `#devices/${LG_TV}` });
  await page.waitForSelector("#deviceStatus");
  await page.click('[data-tab="commands"]');
  const results = [];
  const tap = async (name) => {
    await page.evaluate(() => document.querySelectorAll(".snackbar").forEach((s) => s.remove()));
    await row(page, name).click();
    await page.waitForFunction(() => {
      const s = document.querySelector("#deviceStatus");
      return s && s.dataset.kind && s.dataset.kind !== "sending";
    });
    await sleep(150);
    const status = await page.$eval("#deviceStatus", (s) => ({ text: s.textContent, kind: s.dataset.kind }));
    const snack = await page.evaluate(() => document.querySelector(".snackbar")?.textContent ?? "");
    results.push({ name, ...status, snackbar: snack });
    return { ...status, snack };
  };
  // An IP device's lost registration (PR #290's ip-reauth evidence).
  await control("engine", { cmd: "harmony.engine?holdaction", code: 403, msg: "Reauthentication required" });
  let r = await tap("Mute");
  assert.equal(r.kind, "error");
  assert.match(r.snack, /needs to be paired with it again in the hub's own web app \(engine code 403\)/);
  assert.equal(await page.$("text=Pair now"), null, "no pairing button without a pairing page");
  // A 403 for anything else: the engine's words, no pairing claim.
  await control("engine", { cmd: "harmony.engine?holdaction", code: 403, msg: "Forbidden" });
  r = await tap("Mute");
  assert.match(r.snack, /the hub refused it: Forbidden \(engine code 403\)/);
  assert.doesNotMatch(r.snack + r.text, /pair/i);
  // 506: not connected over Bluetooth.
  await control("engine", { cmd: "harmony.engine?holdaction", code: 506, msg: "Bluetooth connection timeout" });
  r = await tap("Mute");
  assert.match(r.snack, /isn't connected to the hub over Bluetooth.*\(engine code 506\)/);
  // An engine refusal with its own code.
  await control("engine", { cmd: "harmony.engine?holdaction", code: 566, msg: "Command not found for device id:74521691" });
  r = await tap("Mute");
  assert.match(r.snack, /the hub has no such command for this device \(engine code 566\)/);
  // The engine works again: the next send shows its own result; nothing claims the device was fixed.
  await control("engine", { cmd: "harmony.engine?holdaction", code: null });
  r = await tap("Amazon");
  assert.equal(r.kind, "ok");
  assert.doesNotMatch(r.text, /pair|refused|engine code/i);
  assert.equal(r.snack, "", "a success shows no snackbar");
  // No answer: may have been sent; never "not sent", never a pairing hint.
  await control("silence", { cmd: "harmony.engine?holdaction", on: true });
  r = await tap("Mute");
  assert.match(r.text + r.snack, /may have been sent/);
  assert.doesNotMatch(r.text + r.snack, /pair|not sent/i);
  writeResult(`pr290-send-failures-${ENGINE}`, results);
});

test("an activity start the engine refuses shows its reason; the hub's state stays what it reports", async () => {
  const { page } = await openGateway(browser, { hash: "#activities" });
  await control("engine", { cmd: "harmony.engine?startactivity", code: 506, msg: "Bluetooth connection timeout",
    data: { deviceId: LG_TV } });
  await page.click(`#view-activities-home [data-start="${SMART_TV}"]`);
  await page.waitForSelector(".snackbar.is-error");
  const text = await page.textContent(".snackbar");
  assert.match(text, /Couldn't start Smart TV — the device isn't connected to the hub over Bluetooth/);
  assert.match(text, /engine code 506/);
  await go(page, "#activities");
  assert.equal(await page.$(".run-card"), null, "nothing shows as running");
  await control("engine", { cmd: "harmony.engine?startactivity", code: 500, msg: "Activity failed" });
  await page.evaluate(() => document.querySelectorAll(".snackbar").forEach((s) => s.remove()));
  await go(page, "#activities");
  await page.click(`#view-activities-home [data-start="${SMART_TV}"]`);
  await page.waitForSelector(".snackbar.is-error");
  assert.match(await page.textContent(".snackbar"), /the hub refused it: Activity failed \(engine code 500\)/);
});
