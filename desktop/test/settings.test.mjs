import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import vm from "node:vm";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const { buildAppMenuTemplate } = require("../src/menu.js");
const {
  DEFAULT_CLIENT_ID,
  DEFAULT_PORT,
  basicAuthHeader,
  createSettingsStore,
} = require("../src/settings.js");

function makeFakeSafeStorage(available = true) {
  return {
    isEncryptionAvailable: () => available,
    encryptString: (str) =>
      Buffer.from(`ENC:${Buffer.from(str, "utf8").toString("base64")}`, "utf8"),
    decryptString: (buf) => {
      const text = Buffer.from(buf).toString("utf8");
      assert.ok(text.startsWith("ENC:"));
      return Buffer.from(text.slice(4), "base64").toString("utf8");
    },
  };
}

test("settings store persists hub host, port, and client_id override in settings.json", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-settings-test-"));
  try {
    const store = createSettingsStore({
      dir,
      safeStorage: makeFakeSafeStorage(true),
      env: {},
    });

    assert.equal(store.getHub(), null);
    assert.equal(store.getSettings().effectiveClientId, DEFAULT_CLIENT_ID);

    store.setHub({ host: "10.0.0.20", port: 8080 });
    assert.deepEqual(store.getHub(), { host: "10.0.0.20", port: DEFAULT_PORT });

    store.setClientId("custom-client-id-123");
    assert.equal(store.getSettings().clientId, "custom-client-id-123");
    assert.equal(store.getSettings().effectiveClientId, "custom-client-id-123");

    // Re-read with a new instance using env fallback when clientId cleared
    store.setClientId("");
    const storeWithEnv = createSettingsStore({
      dir,
      safeStorage: makeFakeSafeStorage(true),
      env: { MELODIOUS_CLIENT_ID: "env-client-id-456" },
    });
    assert.deepEqual(storeWithEnv.getHub(), { host: "10.0.0.20", port: 8080 });
    assert.equal(storeWithEnv.getSettings().effectiveClientId, "env-client-id-456");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("hub password is encrypted with safeStorage and never stored if safeStorage is unavailable", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-auth-test-"));
  try {
    const store = createSettingsStore({
      dir,
      safeStorage: makeFakeSafeStorage(true),
    });

    store.setHub({ host: "10.0.0.20", port: 8080 });
    const saved = store.setHubAuth({ username: "admin", password: "secret-password" });
    assert.equal(saved.stored, true);
    assert.equal(saved.header, basicAuthHeader("admin", "secret-password"));

    // Encrypted file exists with 0600 permissions and does not contain plaintext password
    const authFile = path.join(dir, "hub-auth.bin");
    assert.equal(fs.existsSync(authFile), true);
    const rawOnDisk = fs.readFileSync(authFile, "utf8");
    assert.equal(rawOnDisk.includes("secret-password"), false);
    // Windows has no file modes; the profile folder's ACL covers the file there.
    const mode = fs.statSync(authFile).mode & 0o777;
    if (process.platform !== "win32") assert.equal(mode, 0o600);

    // Reloading reads back decrypted credentials
    const reloaded = createSettingsStore({
      dir,
      safeStorage: makeFakeSafeStorage(true),
    });
    assert.deepEqual(reloaded.getHubAuth(), {
      username: "admin",
      header: basicAuthHeader("admin", "secret-password"),
    });

    // Credential scoping: the saved header is only returned for its own hub.
    assert.equal(
      reloaded.getHubAuthHeader({ host: "10.0.0.20", port: 8080 }),
      basicAuthHeader("admin", "secret-password")
    );
    assert.equal(reloaded.getHubAuthHeader({ host: "10.0.0.21", port: 8080 }), null);
    assert.equal(reloaded.getHubAuthHeader({ host: "10.0.0.20", port: 8081 }), null);

    // When safeStorage is unavailable, nothing is stored
    const dirNoEnc = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-noenc-test-"));
    try {
      const noEncStore = createSettingsStore({
        dir: dirNoEnc,
        safeStorage: makeFakeSafeStorage(false),
      });
      const res = noEncStore.setHubAuth({ username: "admin", password: "secret-password" });
      assert.equal(res.stored, false);
      assert.equal(noEncStore.getHubAuth(), null);
      assert.equal(fs.existsSync(path.join(dirNoEnc, "hub-auth.bin")), false);
    } finally {
      fs.rmSync(dirNoEnc, { recursive: true, force: true });
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("Logitech tokens are encrypted with safeStorage (0600) and never stored when safeStorage is unavailable", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-tokens-test-"));
  try {
    const store = createSettingsStore({
      dir,
      safeStorage: makeFakeSafeStorage(true),
    });

    assert.equal(store.hasLogitechTokens(), false);
    const saved = store.setLogitechTokens({
      access_token: "acc-123",
      id_token: "id-456",
      refresh_token: "ref-789",
    });
    assert.equal(saved.stored, true);
    assert.equal(store.hasLogitechTokens(), true);

    const tokenFile = path.join(dir, "logitech-tokens.bin");
    assert.equal(fs.existsSync(tokenFile), true);
    const rawOnDisk = fs.readFileSync(tokenFile, "utf8");
    assert.equal(rawOnDisk.includes("acc-123"), false);
    assert.equal(rawOnDisk.includes("ref-789"), false);
    if (process.platform !== "win32") assert.equal(fs.statSync(tokenFile).mode & 0o777, 0o600);

    const reloaded = createSettingsStore({
      dir,
      safeStorage: makeFakeSafeStorage(true),
    });
    assert.deepEqual(reloaded.getLogitechTokens(), {
      access_token: "acc-123",
      id_token: "id-456",
      refresh_token: "ref-789",
    });

    reloaded.clearLogitechTokens();
    assert.equal(reloaded.getLogitechTokens(), null);
    assert.equal(fs.existsSync(tokenFile), false);

    const denied = createSettingsStore({ dir, safeStorage: {
      ...makeFakeSafeStorage(true),
      encryptString() { throw new Error("Keychain access refused"); },
    } });
    assert.deepEqual(denied.setLogitechTokens({ access_token: "fixture-access", id_token: "fixture-identity" }), { stored: false });
    assert.equal(fs.existsSync(tokenFile), false);

    const dirNoEnc = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-tokens-noenc-"));
    try {
      const noEncStore = createSettingsStore({
        dir: dirNoEnc,
        safeStorage: makeFakeSafeStorage(false),
      });
      const res = noEncStore.setLogitechTokens({
        access_token: "acc-123",
        id_token: "id-456",
        refresh_token: "ref-789",
      });
      assert.equal(res.stored, false);
      assert.equal(noEncStore.getLogitechTokens(), null);
      assert.equal(fs.existsSync(path.join(dirNoEnc, "logitech-tokens.bin")), false);
    } finally {
      fs.rmSync(dirNoEnc, { recursive: true, force: true });
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("remembered hubs: old single-hub settings migrate to one named hub with its sign-in", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-migrate-test-"));
  try {
    fs.writeFileSync(
      path.join(dir, "settings.json"),
      JSON.stringify({ host: "10.0.0.20", port: 8080, clientId: "" })
    );
    const header = basicAuthHeader("admin", "secret-password");
    const payload = JSON.stringify({ username: "admin", header, host: "10.0.0.20", port: 8080 });
    fs.writeFileSync(
      path.join(dir, "hub-auth.bin"),
      Buffer.from(`ENC:${Buffer.from(payload, "utf8").toString("base64")}`, "utf8")
    );
    const store = createSettingsStore({ dir, safeStorage: makeFakeSafeStorage(true), env: {} });
    const hubs = store.listHubs();
    assert.equal(hubs.length, 1);
    assert.equal(hubs[0].host, "10.0.0.20");
    assert.equal(hubs[0].port, 8080);
    assert.match(hubs[0].name, /^[a-z]+_[a-z]+$/);
    assert.equal(store.getActiveHubId(), hubs[0].id);
    assert.deepEqual(store.getHub(), { host: "10.0.0.20", port: 8080 });
    assert.equal(store.getHubAuthHeader(hubs[0]), header);
    const onDisk = JSON.parse(fs.readFileSync(path.join(dir, "settings.json"), "utf8"));
    assert.ok(Array.isArray(onDisk.hubs) && onDisk.hubs.length === 1);
    assert.equal(onDisk.hubs[0].name, hubs[0].name);
    assert.equal(onDisk.active, hubs[0].id);
    const again = createSettingsStore({ dir, safeStorage: makeFakeSafeStorage(true), env: {} });
    assert.equal(again.listHubs()[0].name, hubs[0].name);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("remembered hubs: untagged legacy credential belongs to the migrated hub only", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-migrate-auth-test-"));
  try {
    fs.writeFileSync(
      path.join(dir, "settings.json"),
      JSON.stringify({ host: "10.0.0.20", port: 8080, clientId: "" })
    );
    const header = basicAuthHeader("admin", "secret-password");
    const payload = JSON.stringify({ username: "admin", header });
    fs.writeFileSync(
      path.join(dir, "hub-auth.bin"),
      Buffer.from(`ENC:${Buffer.from(payload, "utf8").toString("base64")}`, "utf8")
    );
    const store = createSettingsStore({ dir, safeStorage: makeFakeSafeStorage(true), env: {} });
    const hubs = store.listHubs();
    assert.equal(hubs.length, 1);
    assert.equal(store.getHubAuthHeader(hubs[0]), header);
    assert.equal(store.getHubAuthHeader({ host: "10.0.0.21", port: 8080 }), null);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("remembered hubs: add, switch active, per-hub sign-in, and remove", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-hubs-test-"));
  try {
    const store = createSettingsStore({ dir, safeStorage: makeFakeSafeStorage(true), env: {} });
    const a = store.setHub({ host: "10.0.0.20", port: 8080, hubId: "HUB-A" });
    assert.equal(a.added, true);
    assert.equal(a.suggestedName, null);
    const b = store.setHub({ host: "10.0.0.30", port: 8080, hubId: "HUB-B" });
    assert.equal(b.added, true);
    assert.equal(b.suggestedName, b.hub.name);
    assert.notEqual(a.hub.name, b.hub.name);
    assert.match(b.hub.name, /^[a-z]+_[a-z]+$/);
    assert.equal(store.getActiveHubId(), b.hub.id);
    assert.deepEqual(store.getHub(), { host: "10.0.0.30", port: 8080 });
    const a2 = store.setHub({ host: "10.0.0.20", port: 8080, hubId: "HUB-A" });
    assert.equal(a2.added, false);
    assert.equal(a2.hub.id, a.hub.id);
    assert.equal(store.listHubs().length, 2);
    store.setActiveHub(a.hub.id);
    assert.deepEqual(store.getHub(), { host: "10.0.0.20", port: 8080 });
    assert.throws(() => store.setActiveHub("missing"), /no longer remembered/);
    store.setHubAuth({ username: "a", password: "pa", id: a.hub.id });
    store.setHubAuth({ username: "b", password: "pb", id: b.hub.id });
    assert.equal(store.getHubAuthHeader(a.hub), basicAuthHeader("a", "pa"));
    assert.equal(store.getHubAuthHeader(b.hub), basicAuthHeader("b", "pb"));
    assert.equal(store.getHubAuthHeader({ host: "10.0.0.99", port: 8080 }), null);
    store.clearHubAuth({ id: a.hub.id });
    assert.equal(store.getHubAuthHeader(a.hub), null);
    assert.equal(store.getHubAuthHeader(b.hub), basicAuthHeader("b", "pb"));
    store.setHubAuth({ username: "a", password: "pa", id: a.hub.id });
    const removed = store.removeHub(b.hub.id);
    assert.equal(removed.removed, true);
    assert.equal(store.listHubs().length, 1);
    assert.equal(store.getHubAuthHeader(b.hub), null);
    assert.equal(store.getHubAuthHeader(a.hub), basicAuthHeader("a", "pa"));
    const removedActive = store.removeHub(a.hub.id);
    assert.equal(removedActive.removed, true);
    assert.equal(removedActive.active, null);
    assert.equal(store.getHub(), null);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("remembered hubs: a hub that moves address is recognised by hubId and keeps its sign-in", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-dhcp-test-"));
  try {
    const store = createSettingsStore({ dir, safeStorage: makeFakeSafeStorage(true), env: {} });
    const first = store.setHub({ host: "10.0.0.20", port: 8080, hubId: "HUB-A" });
    store.setHubAuth({ username: "a", password: "pa", id: first.hub.id });
    const moved = store.setHub({ host: "10.0.0.77", port: 8080, hubId: "HUB-A" });
    assert.equal(moved.added, false);
    assert.equal(moved.hub.id, first.hub.id);
    assert.equal(moved.hub.host, "10.0.0.77");
    assert.equal(store.listHubs().length, 1);
    assert.equal(
      store.getHubAuthHeader({ host: "10.0.0.77", port: 8080, hubId: "HUB-A" }),
      basicAuthHeader("a", "pa")
    );
    assert.equal(store.getHubAuthHeader({ host: "10.0.0.20", port: 8080 }), null);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("remembered hubs: rename sticks, stays unique, and rejects bad names", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-rename-test-"));
  try {
    const store = createSettingsStore({ dir, safeStorage: makeFakeSafeStorage(true), env: {} });
    const a = store.setHub({ host: "10.0.0.20", port: 8080 });
    const b = store.setHub({ host: "10.0.0.30", port: 8080 });
    const renamed = store.renameHub(a.hub.id, "Living Room");
    assert.equal(renamed.name, "Living Room");
    assert.throws(() => store.renameHub(b.hub.id, "living room"), /already used/);
    assert.throws(() => store.renameHub(b.hub.id, "   "), /Enter a name/);
    assert.throws(() => store.renameHub("missing", "x"), /no longer remembered/);
    store.renameHub(a.hub.id, "LIVING ROOM");
    assert.equal(
      store.listHubs().find((h) => h.id === a.hub.id).name,
      "LIVING ROOM"
    );
    assert.throws(
      () => store.setHub({ host: "10.0.0.40", port: 8080, name: "living room" }),
      /already used/
    );
    const suggested = store.suggestHubName();
    assert.match(suggested, /^[a-z]+_[a-z]+$/);
    const again = createSettingsStore({ dir, safeStorage: makeFakeSafeStorage(true), env: {} });
    assert.equal(
      again.listHubs().find((h) => h.id === a.hub.id).name,
      "LIVING ROOM"
    );
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("app menu names the desktop settings page App Settings… on macOS, Windows, and Linux", () => {
  for (const [platform, topLabel] of [["darwin", "Melodious"], ["win32", "File"], ["linux", "File"]]) {
    let opened = 0;
    const template = buildAppMenuTemplate({
      appName: "Melodious",
      platform,
      wizardAvailable: true,
      onOpenSettings: () => { opened += 1; },
    });
    assert.equal(template[0].label, topLabel);
    const labels = template[0].submenu.map((i) => i.label).filter(Boolean);
    assert.ok(labels.includes("App Settings…"), `${platform}: missing App Settings…`);
    assert.ok(!labels.includes("Settings…"), `${platform}: bare Settings… must be renamed`);
    const item = template[0].submenu.find((i) => i.label === "App Settings…");
    item.click();
    assert.equal(opened, 1);
  }
});

test("desktop App Settings page titles itself App Settings and links to hub Settings only when connected", async () => {
  const src = fs.readFileSync(new URL("../src/connect/connect.js", import.meta.url), "utf8");
  async function runConnectWithHub(hub) {
    let clickHandler = null;
    let openShellCalls = 0;
    const doc = {
      title: "",
      __el: {
        connectRoot: { innerHTML: "", addEventListener: (ev, fn) => { if (ev === "click") clickHandler = fn; } },
        connectAppbar: { hidden: true },
        connectAppbarTitle: { textContent: "" },
        connectAppbarActions: { innerHTML: "" },
        settingsBackBtn: { hidden: true, addEventListener: () => {} },
        snackbars: { appendChild: () => {} },
      },
      getElementById: (id) => doc.__el[id] || null,
      createElement: () => ({ className: "", textContent: "", setAttribute: () => {}, remove: () => {} }),
      addEventListener: () => {},
    };
    const win = {
      document: doc,
      location: { hash: "", reloadCalls: 0, reload() { this.reloadCalls += 1; } },
      scrollTo: () => {},
      matchMedia: () => ({ matches: false, addEventListener: () => {} }),
      melodiousDesktop: {
        hub: {
          getState: async () => ({
            mode: "settings",
            wizardDevAvailable: false,
            hub,
            hubs: hub ? [{ id: "h1", ...hub, name: "Living Room" }] : [],
            activeHubId: hub ? "h1" : null,
            activeHub: hub ? { id: "h1", ...hub, name: "Living Room" } : null,
            reachability: {},
            hasHubAuth: false,
            hubUsername: "",
            logitechSignedIn: false,
            encryptionAvailable: true,
            clientId: "",
            defaultClientId: "default-id",
            unreachableError: null,
          }),
          discover: async () => [],
          onUnreachable: () => {},
          openShell: async () => { openShellCalls += 1; return { ok: true, mode: "shell" }; },
        },
        catalog: { status: async () => ({ signedIn: false }) },
        updates: { get: async () => null },
      },
    };
    win.window = win;
    vm.runInNewContext(src, {
      window: win,
      document: doc,
      navigator: {},
      setTimeout: () => 0,
      clearTimeout: () => {},
      URLSearchParams,
    });
    await new Promise((r) => setTimeout(r, 15));
    return { doc, win, clickHandler, getOpenShellCalls: () => openShellCalls };
  }

  const disconnected = await runConnectWithHub(null);
  assert.equal(disconnected.doc.title, "App Settings · Melodious");
  assert.equal(disconnected.doc.__el.connectAppbarTitle.textContent, "App Settings");
  assert.doesNotMatch(disconnected.doc.__el.connectRoot.innerHTML, /id="openHubSettingsBtn"/);

  const connected = await runConnectWithHub({ host: "10.0.0.20", port: 8080 });
  assert.equal(connected.doc.title, "App Settings · Melodious");
  assert.equal(connected.doc.__el.connectAppbarTitle.textContent, "App Settings");
  assert.match(connected.doc.__el.connectRoot.innerHTML, /id="openHubSettingsBtn"/);
  assert.match(connected.doc.__el.connectRoot.innerHTML, /Open hub Settings/);
  await connected.clickHandler({
    target: { closest: (sel) => (sel === "#openHubSettingsBtn" ? {} : null) },
  });
  assert.equal(connected.getOpenShellCalls(), 1);
  assert.equal(connected.win.location.hash, "#settings");
  assert.equal(connected.win.location.reloadCalls, 1);
});
