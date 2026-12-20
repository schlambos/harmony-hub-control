import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";
import test from "node:test";

test("preload exposes version 1 and exactly seven fixed catalog invoke channels with plain errors", async () => {
  let bridge;
  const calls = [];
  const ipcRenderer = {
    on() {},
    async invoke(channel, args) {
      calls.push([channel, args]);
      if (args?.model === "FAIL") throw new Error("Error invoking remote method 'catalog:search': Error: Sign in to Logitech first");
      return { signedIn: true };
    },
  };
  vm.runInNewContext(readFileSync(new URL("../src/preload.js", import.meta.url), "utf8"), {
    require: () => ({ ipcRenderer, contextBridge: { exposeInMainWorld(name, value) { assert.equal(name, "melodiousDesktop"); bridge = value; } } }),
  });
  assert.equal(bridge.version, 1);
  assert.deepEqual(Object.keys(bridge.catalog), ["status", "signIn", "signOut", "checkModel", "search", "download", "remoteImage"]);
  for (const key of Object.keys(bridge.catalog)) await bridge.catalog[key]({ id: 1, manufacturer: "Sony", model: "Fixture" });
  assert.deepEqual(calls.map(([channel]) => channel), ["catalog:status", "catalog:sign-in", "catalog:sign-out", "catalog:check-model", "catalog:search", "catalog:download", "catalog:remote-image"]);
  await assert.rejects(bridge.catalog.search({ manufacturer: "Sony", model: "FAIL" }), /^Error: Sign in to Logitech first$/);
  assert.deepEqual(Object.keys(bridge.hub), ["getState", "listHubs", "suggestHubName", "switchHub", "renameHub", "removeHub", "discover", "connect", "saveHubAuth", "clearHubAuth", "forgetHub", "saveClientId", "confirmSwitch", "openShell", "openConnect", "openSettings", "openWizard"]);
  await bridge.hub.openWizard();
  assert.deepEqual(calls.at(-1), ["desktop:open-wizard", undefined]);

  const lastCall = () => JSON.parse(JSON.stringify(calls.at(-1)));
  await bridge.hub.switchHub("hub-1");
  assert.deepEqual(lastCall(), ["desktop:switch-hub", { id: "hub-1" }]);
  await bridge.hub.removeHub("hub-1");
  assert.deepEqual(lastCall(), ["desktop:remove-hub", { id: "hub-1" }]);
  await bridge.hub.clearHubAuth();
  assert.deepEqual(lastCall(), ["desktop:clear-hub-auth", null]);
  await bridge.hub.clearHubAuth({ id: "hub-1" });
  assert.deepEqual(lastCall(), ["desktop:clear-hub-auth", { id: "hub-1" }]);
  await bridge.hub.forgetHub();
  assert.deepEqual(lastCall(), ["desktop:forget-hub", null]);
  await bridge.hub.confirmSwitch("fancy_gorilla");
  assert.deepEqual(lastCall(), ["desktop:confirm-hub-switch", { name: "fancy_gorilla", dirty: false }]);
});

test("preload exposes seven fixed update channels and passes only the documented arguments", async () => {
  let bridge;
  const calls = [];
  const ipcRenderer = {
    on() {},
    async invoke(channel, args) {
      calls.push([channel, args]);
      return {};
    },
  };
  vm.runInNewContext(readFileSync(new URL("../src/preload.js", import.meta.url), "utf8"), {
    require: () => ({ ipcRenderer, contextBridge: { exposeInMainWorld(_name, value) { bridge = value; } } }),
  });
  assert.deepEqual(Object.keys(bridge.updates), ["get", "setEnabled", "setReleaseCandidates", "check", "install", "updateHub", "reinstallHub", "onHubStep", "openRelease"]);
  await bridge.updates.get();
  await bridge.updates.setEnabled(true);
  await bridge.updates.setReleaseCandidates(true);
  await bridge.updates.check();
  await bridge.updates.install();
  await bridge.updates.updateHub();
  await bridge.updates.reinstallHub({ zip: "/etc/passwd" });
  await bridge.updates.openRelease("https://github.com/schlambos/harmony-hub-control/releases/tag/v1.3.0");
  assert.deepEqual(JSON.parse(JSON.stringify(calls)), [
    ["desktop:updates-get", null],
    ["desktop:updates-set-enabled", { enabled: true }],
    ["desktop:updates-set-release-candidates", { enabled: true }],
    ["desktop:updates-check", null],
    ["desktop:updates-install", null],
    ["desktop:updates-update-hub", null],
    ["desktop:updates-reinstall-hub", null],
    ["desktop:updates-open-release", { url: "https://github.com/schlambos/harmony-hub-control/releases/tag/v1.3.0" }],
  ]);

  assert.deepEqual(Object.keys(bridge.wizard), ["detectAndClassify", "usbProbe", "runAction", "installHub", "onEvent"]);
  calls.length = 0;
  await bridge.wizard.detectAndClassify({ userIntent: "fresh", mask: true });
  await bridge.wizard.usbProbe({ action: "probe", mask: true });
  await bridge.wizard.runAction({
    action: "usb-flash-firmware",
    confirmAction: "usb-flash-firmware",
    firmwareFile: "/etc/passwd",
  });
  await bridge.wizard.installHub({
    source: "local",
    host: "192.168.0.235",
    hubId: 20264150,
    hubZipPath: "/etc/passwd",
    keyPath: "/etc/shadow",
  });
  assert.deepEqual(JSON.parse(JSON.stringify(calls)), [
    ["wizard:detect-classify", { userIntent: "fresh", mask: true }],
    ["wizard:usb-probe", { action: "probe", mask: true }],
    ["wizard:run-action", { action: "usb-flash-firmware", confirmAction: "usb-flash-firmware" }],
    ["wizard:install-hub", { source: "local", host: "192.168.0.235", hubId: 20264150 }],
  ]);
});

// Review B5: a view that tracks its own draft (the advanced editor) marks it
// on its section, so edits made in sheets and dialogs outside <main> count
// as unsaved when switching hubs, and a clean draft doesn't.
test("the hub switcher asks about unsaved edits a view reports with data-dirty", async () => {
  let bridge;
  const calls = [];
  const view = { dataset: { dirty: "true" } };
  const document = {
    getElementById: () => null,
    querySelector: (sel) => (sel === ".view.active[data-dirty]" ? view : null),
  };
  vm.runInNewContext(readFileSync(new URL("../src/preload.js", import.meta.url), "utf8"), {
    document,
    window: { location: { protocol: "melodious:", hash: "#editor" }, addEventListener() {} },
    require: () => ({
      ipcRenderer: { on() {}, async invoke(channel, args) { calls.push([channel, args]); return {}; } },
      contextBridge: { exposeInMainWorld(_name, value) { bridge = value; } },
    }),
  });
  await bridge.hub.confirmSwitch("hub");
  assert.equal(calls.at(-1)[1].dirty, true, "no input event was seen, yet the draft is dirty");
  view.dataset.dirty = "false";
  await bridge.hub.confirmSwitch("hub");
  assert.equal(calls.at(-1)[1].dirty, false, "on #editor with a clean draft there is nothing to lose");
});

test("preload removes the unreachable bar when the hub is reachable again", () => {
  const handlers = {};
  let removed = false;
  const bar = {
    remove() {
      removed = true;
    },
  };
  const document = {
    body: null,
    readyState: "complete",
    getElementById: (id) => (id === "desktopUnreachableBar" ? bar : null),
    querySelector: () => null,
  };
  vm.runInNewContext(readFileSync(new URL("../src/preload.js", import.meta.url), "utf8"), {
    document,
    window: { location: { protocol: "melodious:", hash: "#remote" }, addEventListener() {} },
    require: () => ({
      ipcRenderer: {
        on(channel, fn) {
          handlers[channel] = fn;
        },
        async invoke() {
          return {};
        },
      },
      contextBridge: { exposeInMainWorld() {} },
    }),
  });
  assert.equal(typeof handlers["desktop:hub-reachable"], "function", "a reachable event must clear the bar");
  handlers["desktop:hub-reachable"](null, {});
  assert.equal(removed, true);
});
