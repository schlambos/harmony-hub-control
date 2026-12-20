import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { createRequire } from "node:module";
import { deflateSync } from "node:zlib";

const require = createRequire(import.meta.url);
const { _electron: electron } = require("playwright");

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const DESKTOP_DIR = path.resolve(__dirname, "../..");
const REPO_ROOT = path.resolve(DESKTOP_DIR, "..");
const SIM_PORT = Number(process.env.SIM_PORT || 8799);

function wait(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

async function waitForHttp(url, timeoutMs = 10000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const res = await fetch(url);
      if (res.ok) return;
    } catch {}
    await wait(100);
  }
  throw new Error(`Timed out waiting for ${url}`);
}

function startProdPreviewServer(simPort) {
  const shellDir = path.join(DESKTOP_DIR, "build", "shell");
  const page = fs.readFileSync(path.join(shellDir, "index.html"), "utf8");
  const files = {
    "/assets/harmony-shell.js": [
      path.join(shellDir, "harmony-shell.js"),
      "application/javascript; charset=utf-8",
    ],
    "/assets/harmony-shell.css": [
      path.join(shellDir, "harmony-shell.css"),
      "text/css; charset=utf-8",
    ],
  };

  const server = http.createServer((req, res) => {
    const url = new URL(req.url, "http://x");
    if (
      req.method === "GET" &&
      (url.pathname === "/" || url.pathname === "/index.html")
    ) {
      res.writeHead(200, {
        "Content-Type": "text/html; charset=utf-8",
        "Cache-Control": "no-store",
      });
      res.end(page);
      return;
    }
    const file = files[url.pathname];
    if (req.method === "GET" && file) {
      res.writeHead(200, {
        "Content-Type": file[1],
        "Cache-Control": "no-store",
      });
      res.end(fs.readFileSync(file[0]));
      return;
    }
    const proxied = http.request(
      {
        host: "127.0.0.1",
        port: simPort,
        path: req.url,
        method: req.method,
        headers: req.headers,
      },
      (up) => {
        res.writeHead(up.statusCode, up.headers);
        up.pipe(res);
      }
    );
    proxied.on("error", () => {
      res.writeHead(502);
      res.end();
    });
    req.pipe(proxied);
  });

  return new Promise((resolve) => {
    server.listen(0, "127.0.0.1", () => {
      resolve({
        server,
        port: server.address().port,
      });
    });
  });
}

function startAuthProxyServer(simPort) {
  let requireAuth = false;
  const expectedHeader = `Basic ${Buffer.from("owner:hubpass", "utf8").toString("base64")}`;

  const server = http.createServer((req, res) => {
    // Frame bodies like codex_webui: it reads a body only by Content-Length
    // and never parses chunked encoding, so a chunked POST arrives empty.
    if (
      req.method !== "GET" &&
      req.method !== "HEAD" &&
      (req.headers["content-length"] == null || req.headers["transfer-encoding"])
    ) {
      res.writeHead(411, { "Content-Type": "application/json; charset=utf-8" });
      res.end(JSON.stringify({ ok: false, error: "hub requires Content-Length" }));
      return;
    }
    if (requireAuth && req.headers.authorization !== expectedHeader) {
      res.writeHead(401, {
        "Content-Type": "application/json; charset=utf-8",
        "WWW-Authenticate": 'Basic realm="Harmony Hub Control"',
        "Set-Cookie": "hub_session=secret",
      });
      res.end(JSON.stringify({ ok: false, error: "Authentication required" }));
      return;
    }
    const proxied = http.request(
      {
        host: "127.0.0.1",
        port: simPort,
        path: req.url,
        method: req.method,
        headers: req.headers,
      },
      (up) => {
        res.writeHead(up.statusCode, up.headers);
        up.pipe(res);
      }
    );
    proxied.on("error", () => {
      res.writeHead(502);
      res.end();
    });
    req.pipe(proxied);
  });

  return new Promise((resolve) => {
    server.listen(0, "127.0.0.1", () => {
      resolve({
        server,
        port: server.address().port,
        setRequireAuth(val) {
          requireAuth = Boolean(val);
        },
      });
    });
  });
}

test("Playwright _electron end-to-end shell suite against webui-sim", { timeout: 150_000 }, async () => {
  const userDataDir = fs.mkdtempSync(
    path.join(os.tmpdir(), "melodious-e2e-userdata-")
  );
  const shotsDir =
    process.env.MELODIOUS_E2E_SCREENSHOT_DIR ||
    fs.mkdtempSync(path.join(os.tmpdir(), "melodious-e2e-shots-"));
  fs.mkdirSync(shotsDir, { recursive: true });

  const simProc = spawn(
    process.execPath,
    [path.join(REPO_ROOT, "tools/webui-sim/server.mjs")],
    {
      env: { ...process.env, PORT: String(SIM_PORT) },
      stdio: "ignore",
    }
  );

  const preview = await startProdPreviewServer(SIM_PORT);
  const authProxy = await startAuthProxyServer(SIM_PORT);
  let electronApp = null;

  try {
    await waitForHttp(`http://127.0.0.1:${SIM_PORT}/api/system-status`);
    await waitForHttp(`http://127.0.0.1:${preview.port}/api/system-status`);

    electronApp = await electron.launch({
      args: [DESKTOP_DIR],
      env: {
        ...process.env,
        MELODIOUS_E2E: "1",
        MELODIOUS_USER_DATA_DIR: userDataDir,
      },
    });

    const page = await electronApp.firstWindow();
    await page.setViewportSize({ width: 1280, height: 800 });

    // 1. All supported source platforms open the OOB wizard on first run.
    if (["darwin", "win32", "linux"].includes(process.platform)) {
      await page.waitForSelector("#hubSetupWizard", { timeout: 10000 });
      assert.equal(await page.title(), "Hub Setup · Melodious");
      assert.match(await page.textContent("#hubSetupWizard"), /Welcome to Melodious/);
      await page.screenshot({ path: path.join(shotsDir, "oob-wizard-1280.png") });
      await page.click("#wizardUseExistingConnectBtn");
    }
    await page.waitForSelector("#connectForm", { timeout: 10000 });
    assert.equal(await page.title(), "Connect · Melodious");
    if (["darwin", "win32", "linux"].includes(process.platform)) {
      const entryBeforeForm = await page.evaluate(() => {
        const entry = document.getElementById("openWizardConnectBtn");
        const form = document.getElementById("connectForm");
        return Boolean(
          entry && form && (entry.compareDocumentPosition(form) & Node.DOCUMENT_POSITION_FOLLOWING)
        );
      });
      assert.equal(entryBeforeForm, true, "wizard entry sits at the top of Connect, above the address form");
    }

    await page.fill("#connectHost", "127.0.0.1");
    await page.fill("#connectPort", String(SIM_PORT));

    // Take masked connect screenshot before submitting
    await page.evaluate(() => {
      const h = document.getElementById("connectHost");
      if (h) h.value = "hub.local";
      const p = document.getElementById("connectPort");
      if (p) p.value = "8080";
      document.activeElement?.blur();
    });
    await page.screenshot({ path: path.join(shotsDir, "connect-1280.png") });
    await page.fill("#connectHost", "127.0.0.1");
    await page.fill("#connectPort", String(SIM_PORT));

    await page.click("#connectBtn");

    // Lands on the shell's Remote tab
    await page.waitForSelector("#view-remote:not([hidden])", { timeout: 10000 });
    assert.equal(await page.title(), "Remote · Melodious");

    // Find first device ID from sim config for device sub-page checks
    const configRes = await fetch(`http://127.0.0.1:${SIM_PORT}/api/activity-config`);
    const configJson = await configRes.json();
    const firstDeviceId = String(
      configJson.deviceList.DevicesWithFeatures[0].Device["Id-"]
    );

    // 2. Open a reference BrowserWindow against prod-preview at 1280x800 and compare every tab & sub-page
    await electronApp.evaluate(async ({ BrowserWindow }, previewPort) => {
      const refWin = new BrowserWindow({
        width: 1280,
        height: 800,
        show: false,
        webPreferences: {
          contextIsolation: true,
          sandbox: true,
        },
      });
      refWin.webContents.on("will-prevent-unload", (ev) => ev.preventDefault());
      globalThis.__refWin = refWin;
      await refWin.loadURL(`http://127.0.0.1:${previewPort}/#remote`);
    }, preview.port);

    const allWindows = electronApp.windows();
    const refPage = allWindows.find((w) => w !== page);
    assert.ok(refPage, "Reference prod-preview window should be open");
    await refPage.setViewportSize({ width: 1280, height: 800 });

    const routesToVerify = [
      { hash: "#remote", section: "#view-remote", title: "Remote · Melodious", shot: "remote-1280.png" },
      { hash: "#activities", section: "#view-activities-home", title: "Activities · Melodious", shot: "activities-1280.png" },
      { hash: "#wizard", section: "#view-wizard", title: "Activity setup · Melodious", shot: "wizard-1280.png" },
      { hash: "#editor", section: "#view-activities", title: "Advanced editor · Melodious", shot: "editor-1280.png" },
      { hash: "#devices", section: "#view-devices", title: "Devices · Melodious", shot: "devices-1280.png" },
      { hash: `#devices/${firstDeviceId}`, section: "#view-devices", title: "Devices · Melodious", shot: "device-detail-1280.png" },
      { hash: `#devices/${firstDeviceId}/settings`, section: "#view-devices", title: "Devices · Melodious", shot: "device-settings-1280.png" },
      { hash: `#devices/${firstDeviceId}/sweep`, section: "#view-devices", title: "Devices · Melodious", shot: "device-sweep-1280.png" },
      { hash: "#devices/lab", section: "#view-devices", title: "Devices · Melodious", shot: "ir-lab-1280.png" },
      { hash: "#settings", section: "#view-settings", title: "Settings · Melodious", shot: "settings-1280.png" },
      { hash: "#bluetooth", section: "#view-bluetooth", title: "Bluetooth · Melodious", shot: "bluetooth-1280.png" },
      { hash: "#mqtt", section: "#view-mqtt", title: "MQTT · Melodious", shot: "mqtt-1280.png" },
      { hash: "#wifi", section: "#view-wifi", title: "Wi-Fi · Melodious", shot: "wifi-1280.png" },
      { hash: "#backup", section: "#view-backup", title: "Backup · Melodious", shot: "backup-1280.png" },
      { hash: "#system", section: "#view-system", title: "System · Melodious", shot: "system-1280.png" },
    ];

    for (const r of routesToVerify) {
      await Promise.all([
        page.evaluate((h) => {
          window.location.hash = h;
        }, r.hash),
        refPage.evaluate((h) => {
          window.location.hash = h;
        }, r.hash),
      ]);

      await page.waitForSelector(`${r.section}:not([hidden])`, { timeout: 10000 });
      await refPage.waitForSelector(`${r.section}:not([hidden])`, { timeout: 10000 });

      assert.equal(await page.title(), r.title, `Title mismatch on ${r.hash}`);
      assert.equal(await refPage.title(), r.title, `Ref title mismatch on ${r.hash}`);

      // Compare rendered structure and layout metrics at 1280 px between desktop shell and prod-preview.
      // Sections become visible before their async content lands, so poll
      // until both snapshots agree instead of trusting a fixed settle delay.
      const snapshotOf = (win) => win.evaluate((sel) => {
        const el = document.querySelector(sel);
        const rect = el.getBoundingClientRect();
        const headings = [...el.querySelectorAll("h1,h2,h3")].map((h) => h.textContent.trim());
        const buttons = [...el.querySelectorAll("button,a.btn,a.m-row")].map((b) => b.textContent.trim());
        return { width: Math.round(rect.width), headings, buttonCount: buttons.length };
      }, r.section);
      let appSnapshot = null;
      let refSnapshot = null;
      for (let attempt = 0; attempt < 100; attempt++) {
        [appSnapshot, refSnapshot] = await Promise.all([snapshotOf(page), snapshotOf(refPage)]);
        const matches =
          appSnapshot.width === refSnapshot.width &&
          appSnapshot.buttonCount === refSnapshot.buttonCount + (r.hash === "#system" ? 1 : 0) &&
          JSON.stringify(appSnapshot.headings) === JSON.stringify(refSnapshot.headings);
        if (matches) break;
        await wait(100);
      }
      assert.deepEqual(
        appSnapshot,
        {
          ...refSnapshot,
          // Only the desktop System panel can offer the shortcut to native Updates.
          buttonCount: refSnapshot.buttonCount + (r.hash === "#system" ? 1 : 0),
        },
        `Desktop shell vs prod-preview layout mismatch on ${r.hash}`
      );

      await page.screenshot({ path: path.join(shotsDir, r.shot) });
    }

    await electronApp.evaluate(() => {
      if (globalThis.__refWin && !globalThis.__refWin.isDestroyed()) {
        globalThis.__refWin.close();
      }
    });

    // 3. Download shows the Save dialog (will-download -> showSaveDialog)
    const downloadSavedPath = path.join(userDataDir, "downloaded-bundle.json");
    await electronApp.evaluate((_electron, targetPath) => {
      globalThis.__saveDialogCalls = [];
      globalThis.__melodiousShowSaveDialog = (_win, opts) => {
        globalThis.__saveDialogCalls.push(opts);
        return targetPath;
      };
    }, downloadSavedPath);

    await page.evaluate(() => {
      window.location.hash = "#backup";
    });
    await page.waitForSelector("#view-backup:not([hidden])");
    await page.evaluate(() => {
      document.querySelector('a[href="/export/bundle"]')?.click();
    });

    // The file exists before the download finishes (Windows writes it in
    // place), so wait until it holds the whole bundle.
    const readBundle = () => {
      try {
        return JSON.parse(fs.readFileSync(downloadSavedPath, "utf8"));
      } catch {
        return null;
      }
    };
    const deadline = Date.now() + 5000;
    let saveCalls = [];
    let bundleData = null;
    while (Date.now() < deadline) {
      saveCalls = await electronApp.evaluate(() => globalThis.__saveDialogCalls || []);
      bundleData = saveCalls.length > 0 ? readBundle() : null;
      if (bundleData) break;
      await wait(100);
    }
    assert.equal(saveCalls.length, 1, "Download should trigger showSaveDialogSync");
    assert.equal(saveCalls[0].defaultPath, "harmony-owner-bundle.json");
    assert.ok(bundleData, "the download is saved whole");
    assert.equal(bundleData.format, "harmony-owner-bundle-v3");

    // 4. Open desktop App Settings (Updates) from the Software panel in the shell.
    await page.evaluate(() => { window.location.hash = "#system"; });
    await page.getByRole("button", { name: "Open desktop Updates" }).click();
    await page.waitForSelector("#connectRoot", { timeout: 10000 });
    assert.equal(await page.title(), "App Settings · Melodious");
    assert.equal((await page.textContent("#connectAppbarTitle")).trim(), "App Settings");
    assert.equal(new URL(page.url()).hash, "#updates");
    assert.ok(await page.isVisible("#forgetHubBtn"));
    assert.ok(await page.isVisible("#clientIdInput"));
    assert.ok(await page.isVisible("#openHubSettingsBtn"));

    // Clicking "Open hub Settings" jumps straight into the hub shell's Settings tab.
    await page.click("#openHubSettingsBtn");
    await page.waitForSelector("#view-settings:not([hidden])", { timeout: 10000 });
    assert.equal(await page.title(), "Settings · Melodious");
    await page.evaluate(() => { window.location.hash = "#system"; });
    await page.getByRole("button", { name: "Open desktop Updates" }).click();
    await page.waitForSelector("#connectRoot", { timeout: 10000 });

    const releaseCandidates = page.getByRole("checkbox", { name: "Release candidates" });
    await page.waitForSelector("#updatesReleaseCandidates:not([disabled])");
    assert.equal(await releaseCandidates.isChecked(), false);
    await releaseCandidates.click();
    await page.waitForSelector("#updatesReleaseCandidates:checked:not([disabled])");
    await page.reload();
    await page.waitForSelector("#updatesReleaseCandidates:checked:not([disabled])");
    await releaseCandidates.click();
    await page.waitForSelector("#updatesReleaseCandidates:not(:checked):not([disabled])");

    // Reinstall / Repair is offered whatever version the hub reports: in the desktop Settings window's Updates section and next to Check for Updates… in the app menu.
    await page.waitForSelector("#updatesReinstallBtn:not([disabled])", { timeout: 10000 });
    assert.equal((await page.textContent("#updatesReinstallBtn")).trim(), "Reinstall / Repair Hub Software…");
    const updateMenuLabels = await electronApp.evaluate(({ Menu }) =>
      Menu.getApplicationMenu().items[0].submenu.items.map((i) => i.label).filter((l) => /Updates|Hub Software/.test(l)));
    assert.deepEqual(updateMenuLabels.sort(), ["Check for Updates…", "Reinstall / Repair Hub Software…"]);

    // Mask address on settings page before screenshot
    await page.evaluate(() => {
      const addr = document.getElementById("currentHubAddress");
      if (addr) addr.textContent = "hub.local:8080";
      const host = document.getElementById("connectHost");
      if (host) host.value = "hub.local";
    });
    await page.screenshot({ path: path.join(shotsDir, "desktop-settings-1280.png") });

    // Point at authProxy port from Settings, then enable auth on authProxy to test 401 in the shell
    await page.fill("#connectHost", "127.0.0.1");
    await page.fill("#connectPort", String(authProxy.port));
    await page.click("#connectBtn");
    // Second hub: the app asks for a name (Your hubs lists both) before entering the shell.
    await page.waitForSelector("#hubNamePrompt", { timeout: 10000 });
    assert.match(await page.inputValue("#hubNameInput"), /^[a-z]+_[a-z]+$/);
    assert.ok(await page.isVisible("#yourHubsList"));
    await page.click("#hubNameSkipBtn");
    await page.waitForSelector("#view-remote:not([hidden])", { timeout: 10000 });

    // 5. A 401 from the hub opens the hub sign-in sheet; saving credentials authenticates and reloads
    authProxy.setRequireAuth(true);
    await page.evaluate(() => {
      fetch("/api/activity-config").catch(() => {});
    });

    await page.waitForSelector("dialog#hubSignInSheet[open]", { timeout: 10000 });
    await page.evaluate(() => {
      const p = document.querySelector("#hubSignInSheet .sheet-text");
      if (p) p.textContent = "Enter the username and password for hub.local.";
    });
    await page.screenshot({ path: path.join(shotsDir, "hub-signin-sheet-1280.png") });
    await page.fill("#hubSignInUser", "owner");
    await page.fill("#hubSignInPass", "hubpass");
    await page.click("#hubSignInSubmit");

    await page.waitForSelector("#view-remote:not([hidden])", { timeout: 10000 });
    await page.waitForFunction(
      () => document.querySelectorAll("dialog#hubSignInSheet").length === 0,
      null,
      { timeout: 10000 }
    );
    assert.equal(await page.locator("dialog#hubSignInSheet").count(), 0);

    // Verify subsequent requests succeed with the saved Basic auth header
    const statusAfterAuth = await page.evaluate(async () => {
      const res = await fetch("/api/system-status");
      return res.status;
    });
    assert.equal(statusAfterAuth, 200);

    // Form POSTs from the page reach the hub with a Content-Length body
    // (activity start and power off, as js/api.js sends them).
    const runReplies = await page.evaluate(async () => {
      const config = await (await fetch("/api/activity-config")).json();
      const first = (config.activityList?.Activities || []).find(
        (a) => String(a["Id-"] ?? a.Id) !== "-1"
      );
      const out = [];
      for (const id of ["-1", String(first["Id-"] ?? first.Id)]) {
        const res = await fetch("/api/activity-run", {
          method: "POST",
          cache: "no-store",
          headers: { "Content-Type": "application/x-www-form-urlencoded" },
          body: new URLSearchParams({ activityId: id }).toString(),
        });
        out.push({ status: res.status, body: await res.json() });
      }
      return out;
    });
    for (const reply of runReplies) {
      assert.equal(reply.status, 200, JSON.stringify(reply.body));
      assert.equal(reply.body.ok, true, JSON.stringify(reply.body));
    }

    // Catalog client stub stays in main; preload, IPC, bundled tab, preview,
    // Content-Length forwarder and simulator persistence are all real.
    const fixture = JSON.parse(fs.readFileSync(path.join(DESKTOP_DIR, "test/fixtures/catalog-fixtures.json"), "utf8"));
    await electronApp.evaluate((_electron, wire) => {
      let signedIn = false;
      globalThis.__catalogCalls = [];
      globalThis.__melodiousCatalogService = {
        status: async () => ({ signedIn }),
        signIn: async () => { globalThis.__catalogCalls.push("signIn"); signedIn = true; return { signedIn }; },
        signOut: async () => { signedIn = false; return { signedIn }; },
        checkModel: async () => ({ found: true, manufacturer: "Sony", model: "STR-DG720" }),
        search: async () => {
          globalThis.__catalogCalls.push("search");
          return [{ id: 167856, manufacturer: "Sony", model: "STR-DG720", displayText: "Sony STR-DG720", deviceType: "Receiver", description: "Catalog fixture" }];
        },
        download: async () => {
          globalThis.__catalogCalls.push("download");
          return { schema_version: "0.2.0", source: "logitech-catalog-via-melodious-desktop", resources: { global_language_commands: wire.getGlobalLanguageCommands.GetGlobalLanguageCommandsResult } };
        },
      };
    }, fixture);
    const labId = await page.evaluate(async () => {
      const r = await fetch("/api/ir-lab-target", { method: "POST", body: "" });
      return (await r.json()).deviceId;
    });
    assert.ok(labId);
    await page.evaluate((id) => { window.location.hash = `#devices/${id}`; }, labId);
    await page.reload(); // The lab was created outside the view's config cache.
    await page.getByRole("tab", { name: /^Commands/ }).click();
    await page.getByRole("button", { name: "Import codes", exact: true }).click();
    assert.deepEqual(await electronApp.evaluate(() => globalThis.__catalogCalls), []);
    await page.getByRole("tab", { name: "Logitech catalog" }).click();
    const catalogPanel = page.locator('[role="tabpanel"][id$="panel-catalog"]');
    await catalogPanel.getByRole("button", { name: "Sign in", exact: true }).click();
    await catalogPanel.getByText("Signed in to Logitech", { exact: true }).waitFor();
    await catalogPanel.getByLabel("Brand", { exact: true }).fill("Sony");
    await catalogPanel.getByLabel("Model", { exact: true }).fill("STR-DG7");
    await catalogPanel.getByRole("button", { name: "Search Logitech catalog" }).click();
    await catalogPanel.getByRole("button", { name: "Download", exact: true }).click();
    await catalogPanel.getByRole("button", { name: "Import 4 commands to Temporary IR Test", exact: true }).waitFor();
    assert.match(await catalogPanel.innerText(), /SmartKey — protocol “RC6 Mode 0” is not on this hub/);
    assert.match(await catalogPanel.innerText(), /missing on hub: RC6 Mode 0/);
    assert.deepEqual(await electronApp.evaluate(() => globalThis.__catalogCalls), ["signIn", "search", "download"]);
    // Only synthetic fixtures are on this screen. Mask the target label too.
    await page.evaluate(() => {
      document.querySelectorAll(".sheet-title, .import-sheet button").forEach((el) => {
        if (el.textContent.includes("Temporary IR Test")) el.textContent = el.textContent.replace("Temporary IR Test", "Scratch device");
      });
    });
    await page.screenshot({ path: path.join(shotsDir, "catalog-search-1280.png") });
    await catalogPanel.getByRole("button", { name: "Import 4 commands to Scratch device", exact: true }).scrollIntoViewIfNeeded();
    await page.screenshot({ path: path.join(shotsDir, "catalog-preview-1280.png") });
    await page.setViewportSize({ width: 390, height: 844 });
    // Let the sheet's breakpoint layout paint (two frames) before shooting it.
    await page.evaluate(() => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    await catalogPanel.getByRole("button", { name: "Import 4 commands to Scratch device", exact: true }).scrollIntoViewIfNeeded();
    await page.screenshot({ path: path.join(shotsDir, "catalog-preview-390.png") });
    await page.setViewportSize({ width: 1280, height: 800 });
    const importButton = catalogPanel.getByRole("button", { name: "Import 4 commands to Scratch device", exact: true });
    await importButton.waitFor();
    const importReply = page.waitForResponse((r) => r.url().endsWith("/api/catalog-import") && r.request().method() === "POST");
    await importButton.click();
    assert.equal((await importReply).status(), 200);
    await page.waitForSelector("dialog.import-sheet", { state: "detached" });
    const savedCommands = await page.evaluate(async (id) => {
      const config = await (await fetch("/api/activity-config")).json();
      return config.deviceList.DevicesWithFeatures.find((e) => String(e.Device["Id-"]) === id).Commands;
    }, String(labId));
    assert.equal(savedCommands.length, 4);
    for (const row of savedCommands) {
      const original = fixture.getGlobalLanguageCommands.GetGlobalLanguageCommandsResult.find((c) => c.Name === row.Name);
      assert.equal(row.KeyCode, original.KeyCode);
      assert.equal(row.ProtocolId, original.ProtocolId);
    }
    console.log("catalog e2e: search → download → preview (4 importable, 1 skipped with reason) → import/read-back: OK");

    // 6. Navigation to another origin is cancelled; https: window.open goes to shell.openExternal
    await electronApp.evaluate(() => {
      globalThis.__externalOpened = [];
      globalThis.__melodiousOpenExternal = async (url) => {
        globalThis.__externalOpened.push(url);
      };
    });

    await page.evaluate(() => {
      window.open("https://example.com/docs", "_blank");
      window.open("http://example.com/insecure", "_blank");
    });
    // The https: open is handed to the main-process stub asynchronously;
    // poll until it lands (the http: open is refused, so it never lands).
    let externalOpened = [];
    for (let attempt = 0; attempt < 100 && externalOpened.length === 0; attempt++) {
      externalOpened = await electronApp.evaluate(() => globalThis.__externalOpened || []);
      if (externalOpened.length === 0) await wait(100);
    }
    assert.deepEqual(externalOpened, ["https://example.com/docs"]);
    assert.equal(electronApp.windows().length, 1);

    await page.evaluate(() => {
      window.location.href = "https://example.com/should-be-cancelled";
    });
    // A cancelled navigation leaves this document painting frames; an
    // allowed one would replace it. Two painted frames settle the question
    // without a fixed delay.
    await page.evaluate(() => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    assert.ok(page.url().startsWith("melodious://app/"));

    // 7. Unreachable hub returns 502 and offers the connect screen
    authProxy.server.closeAllConnections?.();
    await new Promise((r) => authProxy.server.close(r));
    // Two failed requests in a row: one alone does not raise the bar.
    const status502 = await page.evaluate(async () => {
      await fetch("/api/system-status");
      const res = await fetch("/api/system-status");
      return res.status;
    });
    assert.equal(status502, 502);
    const hasConnectBtn = await page.evaluate(() =>
      Boolean(document.getElementById("openConnectScreenBtn"))
    );
    assert.equal(hasConnectBtn, true);
    await page.evaluate(() => {
      document.getElementById("openConnectScreenBtn")?.click();
    });
    await page.waitForSelector("#connectForm", { timeout: 10000 });
    assert.equal(await page.title(), "Connect · Melodious");
  } finally {
    if (electronApp) {
      await electronApp.close();
    }
    simProc.kill();
    preview.server.closeAllConnections?.();
    authProxy.server.closeAllConnections?.();
    await new Promise((r) => preview.server.close(() => r()));
    await new Promise((r) => authProxy.server.close(() => r()));
    fs.rmSync(userDataDir, { recursive: true, force: true });
    if (!process.env.MELODIOUS_E2E_SCREENSHOT_DIR) {
      fs.rmSync(shotsDir, { recursive: true, force: true });
    }
  }
});

test(
  "Playwright _electron Root & Setup Wizard 1-2-3 guided flow and packaged gating",
  { timeout: 120_000 },
  async () => {
    const userDataDir = fs.mkdtempSync(
      path.join(os.tmpdir(), "melodious-wiz-e2e-userdata-")
    );
    const wizSimPort = SIM_PORT + 11;
    const simProc = spawn(
      process.execPath,
      [path.join(REPO_ROOT, "tools/webui-sim/server.mjs")],
      {
        env: { ...process.env, PORT: String(wizSimPort) },
        stdio: "ignore",
      }
    );

    let electronApp = null;
    try {
      await waitForHttp(`http://127.0.0.1:${wizSimPort}/api/system-status`);

      electronApp = await electron.launch({
        args: [DESKTOP_DIR],
        env: {
          ...process.env,
          MELODIOUS_E2E: "1",
          MELODIOUS_USER_DATA_DIR: userDataDir,
        },
      });

      const page = await electronApp.firstWindow();
      await page.setViewportSize({ width: 1280, height: 840 });
      // Fresh profiles open the OOB wizard on every supported source platform.
      await page.waitForSelector("#hubSetupWizard", { timeout: 10000 });

      // 1. Packaged / gated-off check (isWizardAvailable = false): hides all wizard UI & rejects IPC
      await electronApp.evaluate(() => {
        globalThis.__melodiousWizardAvailable = false;
      });
      await page.reload();
      await page.waitForSelector("#connectForm", { timeout: 10000 });
      assert.equal(await page.locator("#openWizardConnectBtn").count(), 0);
      assert.equal(await page.locator("#hubSetupWizard").count(), 0);

      await electronApp.evaluate(({ Menu }) => {
        const menu = Menu.getApplicationMenu();
        const sub = menu.items[0]?.submenu;
        sub?.items.find((i) => i.label === "App Settings…")?.click();
      });
      await page.waitForSelector("#clientIdInput", { timeout: 10000 });
      assert.equal(await page.locator("#openWizardSettingsBtn").count(), 0);

      const gatedErr = await page.evaluate(async () => {
        try {
          await window.melodiousDesktop.wizard.detectAndClassify({});
          return "";
        } catch (err) {
          return String(err?.message || err);
        }
      });
      assert.match(gatedErr, /Root Wizard dev actions are not available/);
      const gatedOpenWizard = await page.evaluate(() =>
        window.melodiousDesktop.hub.openWizard()
      );
      assert.equal(gatedOpenWizard.ok, false);

      // 2. Enable source-mode wizard availability + install deterministic offline wizard stubs
      await electronApp.evaluate((_electron, { simPort }) => {
        const classifyHubSignals = globalThis.__melodiousClassifyHubSignals;
        globalThis.__melodiousWizardAvailable = true;
        globalThis.__wizardSimMode = "fresh";
        globalThis.__wizardFailNextAction = "";
        globalThis.__wizardActionCalls = [];
        globalThis.__wizardInstallCalls = [];
        globalThis.__wizardDetectHosts = [];

        globalThis.__melodiousWizardOverrides = {
          detectAndClassify: async (opts) => {
            globalThis.__wizardDetectHosts.push(opts.host || "");
            opts.onEvent?.({
              type: "step",
              step: "usb-preflight",
              message: "Reading /rf/deviceinfo over USB HID",
            });
            const isProvMode = globalThis.__wizardSimMode === "provisioned";
            const classified = classifyHubSignals({
              userIntent: opts.userIntent,
              ssdpCandidates: isProvMode
                ? [{ host: "127.0.0.1", webUiPort: 8080, hbusPort: 8088 }]
                : [],
              webUiProbe: null,
              bridgeResult: isProvMode
                ? {
                    usb: { ok: false, connected: false, deviceCount: 0 },
                    lan: {
                      ok: true,
                      host: "127.0.0.1",
                      provisionInfo: {
                        ok: true,
                        provisioned: true,
                        mode: 3,
                        activeRemoteId: 15984321,
                        hasActiveRemoteId: true,
                        remoteIdType: "number",
                      },
                      ports: { 8080: false, 8088: true, 5222: true, 22: false },
                    },
                  }
                : {
                    usb: {
                      ok: true,
                      connected: true,
                      deviceCount: 1,
                      device: { backend: "hidapi", vendorId: "046D", productId: "C129" },
                      preflight: { ok: true, hasHubId: false, pairedDeviceCount: 0 },
                      sysinfo: { ok: true, fwVer: "4.15.600", skinDecimal: 106, ramSize: "64MB" },
                      provisionInfo: { ok: true, provisioned: false, mode: null },
                      discoveryInfo: { ok: true, provisioned: false, currentFwVersion: "4.15.600" },
                      usbWedge: false,
                    },
                    lan: { ok: false, skipped: true, ports: {} },
                  },
              mask: opts.mask,
            });
            return {
              ok: true,
              bridgeOk: true,
              bridgeExitCode: 0,
              pythonPath: "python3",
              bridgeError: null,
              events: [],
              ...classified,
            };
          },
          runWizardAction: async (opts) => {
            globalThis.__wizardActionCalls.push({
              action: opts.action,
              confirmAction: opts.confirmAction,
              host: opts.host,
              ssid: opts.ssid,
              hasPassword: Boolean(opts.password),
              passwordValue: opts.password,
              remoteId: opts.remoteId,
              remoteIdType: typeof opts.remoteId,
            });
            opts.onEvent?.({
              type: "step",
              step: opts.action,
              message: `Simulated ${opts.action}`,
            });
            if (globalThis.__wizardFailNextAction === opts.action) {
              globalThis.__wizardFailNextAction = "";
              return {
                ok: false,
                action: opts.action,
                error: `Simulated transient failure on ${opts.action}`,
                result: { ok: false, usbWedge: true },
              };
            }
            if (opts.action === "usb-wifi-scan") {
              return {
                ok: true,
                action: opts.action,
                result: {
                  ok: true,
                  wifiScan: {
                    networkCount: 1,
                    networks: [
                      { ssid: "Home24GHz", encryption: "WPA2-PSK", signal_strength: 192 },
                    ],
                  },
                },
              };
            }
            if (opts.action === "usb-wifi-connect") {
              return {
                ok: true,
                action: opts.action,
                result: { ok: true, wifiConnect: { ok: true, ssid: opts.ssid } },
              };
            }
            if (opts.action === "usb-wifi-status") {
              return {
                ok: true,
                action: opts.action,
                result: {
                  ok: true,
                  wifiStatus: { ok: true, ipAddress: "127.0.0.1", ssid: "Home24GHz" },
                },
              };
            }
            if (opts.action === "usb-root" || opts.action === "lan-root-xmpp") {
              return {
                ok: true,
                action: opts.action,
                result: {
                  ok: true,
                  root: {
                    ok: true,
                    action: opts.action,
                    transport: opts.action === "usb-root" ? "usb" : "lan",
                    host: opts.host,
                    sshPort: 22,
                    sshPortOpen: true,
                  },
                },
              };
            }
            return {
              ok: true,
              action: opts.action,
              result: { ok: true },
            };
          },
          installFreshHub: async (opts) => {
            globalThis.__wizardInstallCalls.push({
              source: opts.source,
              host: opts.host,
              hubId: opts.hubId,
              hubIdType: typeof opts.hubId,
              preflightOnly: opts.preflightOnly,
              removeRootToolLeftovers: opts.removeRootToolLeftovers,
              replaceStaleHostKey: opts.replaceStaleHostKey,
            });
            opts.onEvent?.({
              type: "step",
              step: "install-webui",
              phase: "Checking SSH",
              message: "Checking SSH",
            });
            opts.onEvent?.({
              type: "progress",
              step: "install-webui",
              status: "ok",
              verdict: "ALLOWED",
              message: "Preflight verdict: ALLOWED",
            });
            return {
              ok: true,
              source: opts.source,
              version: "2.1.0",
              host: opts.host,
              port: simPort,
              hubId: opts.hubId,
              preflightOnly: Boolean(opts.preflightOnly),
              exitCode: 0,
              verdict: "ALLOWED",
              webUiReachable: true,
            };
          },
        };
      }, { simPort: wizSimPort });

      const assertTroubleshootingHiddenFromDom = async () => {
        assert.equal(await page.locator('[data-wizard-manual-action="usb-tde-enable"]').count(), 0);
        assert.equal(await page.locator('[data-wizard-manual-action="post-root"]').count(), 0);
        assert.equal(await page.locator("#wizardRunPreflightBtn").count(), 0);
        assert.equal(await page.locator("#wizardMaskIds").count(), 0);
        assert.equal(await page.locator("#wizardIncludeUsb").count(), 0);
      };

      // 3. Settings entry ("Set up or re-root a hub") opens wizard and Back returns to Settings
      await page.reload();
      await page.waitForSelector("#openWizardSettingsBtn", { timeout: 10000 });
      assert.match(await page.textContent("#openWizardSettingsBtn"), /Set up or re-root a hub/);
      const settingsOrder = await page.evaluate(() => {
        const entry = document.getElementById("openWizardSettingsBtn");
        const before = (el) =>
          Boolean(el && entry && (entry.compareDocumentPosition(el) & Node.DOCUMENT_POSITION_FOLLOWING));
        return {
          aboveAddress: before(document.getElementById("connectHost")),
          aboveUpdates: before(document.getElementById("updatesCheckBtn")),
        };
      });
      assert.deepEqual(settingsOrder, { aboveAddress: true, aboveUpdates: true });
      await page.click("#openWizardSettingsBtn");
      await page.waitForSelector("#hubSetupWizard", { timeout: 10000 });
      assert.equal(await page.title(), "Hub Setup · Melodious");
      assert.equal((await page.textContent("#connectAppbarStepNote")).trim(), "Step 1 of 3");
      await assertTroubleshootingHiddenFromDom();

      // Footer link ("Troubleshooting tools") opens dedicated view with manual overrides, and Back to setup removes them from DOM
      await page.click("#wizardOpenTroubleshootingBtn");
      await page.waitForSelector("#wizardTroubleshootingView", { timeout: 10000 });
      assert.equal(await page.locator('[data-wizard-manual-action="usb-tde-enable"]').count(), 1);
      assert.equal(await page.locator('[data-wizard-manual-action="post-root"]').count(), 1);
      assert.equal(await page.locator("#wizardRunPreflightBtn").count(), 1);
      assert.equal(await page.locator("#wizardMaskIds").count(), 1);
      await page.click("#wizardCloseTroubleshootingBtn");
      await page.waitForSelector("#wizardStep1Controls", { timeout: 10000 });
      await assertTroubleshootingHiddenFromDom();

      await page.click("#settingsBackBtn");
      await page.waitForSelector("#openWizardSettingsBtn", { timeout: 10000 });
      assert.equal(await page.title(), "App Settings · Melodious");

      // 3b. hub.openWizard() IPC launches straight into the wizard; Back (no saved hub) returns to Connect
      const openWizardRes = await page.evaluate(async () => {
        const res = await window.melodiousDesktop.hub.openWizard();
        window.location.reload();
        return res;
      });
      assert.deepEqual(openWizardRes, { ok: true, mode: "wizard" });
      await page.waitForSelector("#hubSetupWizard", { timeout: 10000 });
      assert.equal(await page.title(), "Hub Setup · Melodious");
      await page.click("#settingsBackBtn");
      await page.waitForSelector("#connectForm", { timeout: 10000 });

      // 3c. App menu (macOS) or File (Windows/Linux): setup in one click.
      if (["darwin", "win32", "linux"].includes(process.platform)) {
        const menuItemFound = await electronApp.evaluate(({ Menu }) => {
          const item = Menu.getApplicationMenu()?.items[0]?.submenu?.items.find(
            (i) => i.label === "Set Up a New Harmony Hub…"
          );
          item?.click();
          return Boolean(item);
        });
        assert.equal(menuItemFound, true);
        await page.waitForSelector("#hubSetupWizard", { timeout: 10000 });
        await page.click("#settingsBackBtn");
        await page.waitForSelector("#connectForm", { timeout: 10000 });
      }

      // 4. Provisioned 1-click path: Screen 1 -> Screen 3 (lan-root-xmpp -> install) -> Screen 4 (Done)
      await electronApp.evaluate(() => {
        globalThis.__wizardSimMode = "provisioned";
      });
      await page.evaluate(async () => {
        await window.melodiousDesktop.hub.openConnect();
        window.location.reload();
      });
      // No saved hub yet, so Connect opens straight into the OOB wizard;
      // escape to Connect to verify its top entry, then re-enter the wizard.
      await page.waitForSelector("#hubSetupWizard", { timeout: 10000 });
      await page.click("#wizardUseExistingConnectBtn");
      await page.waitForSelector("#openWizardConnectBtn", { timeout: 10000 });
      assert.match(
        await page.textContent("#openWizardConnectBtn"),
        /Set up a new or unrooted Harmony Hub/
      );
      await page.click("#openWizardConnectBtn");
      await page.waitForSelector("#hubSetupWizard", { timeout: 10000 });

      // Mismatch when Fresh is picked against a provisioned hub -> offers Keep Existing Setup & Erase Hub & Start Fresh
      await page.click("#wizardDetectBtn");
      await page.waitForSelector("#wizardMismatchBanner", { timeout: 10000 });
      assert.match(
        await page.textContent("#wizardMismatchBanner"),
        /This hub still has an old setup on it\. You can keep that setup or erase it to start fresh\./
      );
      // Verify Factory Reset sub-screen opens cleanly and returns
      await page.click("#wizardEraseAndStartFreshBtn");
      await page.waitForSelector("#wizardFactoryResetScreen", { timeout: 10000 });
      assert.match(await page.textContent("#wizardConfirmFactoryResetBtn"), /Erase Hub/);
      await page.click("#wizardSubScreenBackBtn");
      await page.waitForSelector("#wizardMismatchBanner", { timeout: 10000 });

      // Keep Existing Setup switches to Provisioned, shows plain-English ready card, and advances to Screen 3
      await page.click("#wizardKeepExistingBtn");
      await page.waitForSelector("#wizardToStep2Btn:not([disabled])", { timeout: 10000 });
      assert.match(await page.textContent("#wizardResultCard"), /Harmony Hub found on Wi-Fi and ready/);
      await page.click("#wizardToStep2Btn");
      await page.waitForSelector("#wizardStep3Install", { timeout: 10000 });
      assert.equal((await page.textContent("#connectAppbarStepNote")).trim(), "Step 3 of 3");
      await assertTroubleshootingHiddenFromDom();

      // Pause-on-error + Try Again check on Screen 3: pauses cleanly at step 2 with recovery hint & hidden logs until toggled
      const wizShotsDir = process.env.MELODIOUS_E2E_SCREENSHOT_DIR || "";
      if (wizShotsDir) {
        fs.mkdirSync(wizShotsDir, { recursive: true });
      }
      await electronApp.evaluate(() => {
        globalThis.__wizardFailNextAction = "lan-root-xmpp";
      });
      await page.click("#wizardInstallMelodiousBtn");
      await page.waitForSelector("#wizardErrorNotice", { timeout: 10000 });
      assert.match(await page.textContent("#wizardInstallMelodiousBtn"), /Try Again/);
      assert.equal(await page.locator("#wizardProgressLog").count(), 0);
      await page.click("#wizardToggleTechDetailsBtn");
      await page.waitForSelector("#wizardProgressLog", { timeout: 10000 });
      assert.match(await page.textContent("#wizardProgressLog"), /Simulated transient failure/);

      // Try Again succeeds cleanly and lands on Screen 4 (Done)
      await page.click("#wizardInstallMelodiousBtn");
      await page.waitForSelector("#wizardStep4DoneCard", { timeout: 10000 });
      assert.equal((await page.textContent("#connectAppbarStepNote")).trim(), "Done");
      assert.match(await page.textContent("#hubSetupWizard"), /Your Harmony Hub is ready!/);
      assert.match(await page.textContent("#wizardOpenHubBtn"), /Open Melodious →/);

      const provRecorded = await electronApp.evaluate(() => ({
        actions: globalThis.__wizardActionCalls.splice(0),
        installs: globalThis.__wizardInstallCalls.splice(0),
        detectHosts: globalThis.__wizardDetectHosts.splice(0),
      }));
      // The guided LAN install turns XMPP on (enable-xmpp) before each
      // lan-root-xmpp attempt (#402); the first root attempt is the
      // simulated transient failure, the second is the successful retry.
      assert.deepEqual(provRecorded.actions.map((a) => a.action), [
        "enable-xmpp",
        "lan-root-xmpp",
        "enable-xmpp",
        "lan-root-xmpp",
      ]);
      assert.deepEqual(provRecorded.installs, [
        {
          source: "latest",
          host: "127.0.0.1",
          hubId: 15984321,
          hubIdType: "number",
          preflightOnly: false,
          removeRootToolLeftovers: true,
          replaceStaleHostKey: true,
        },
      ]);

      // 5. Fresh 4-screen 1-click path: Screen 1 -> Screen 2 (Wi-Fi) -> Screen 3 (TDE -> Provision -> Seed -> USB Root -> Install) -> Screen 4 (Done -> Open Melodious)
      await electronApp.evaluate(() => {
        globalThis.__wizardSimMode = "fresh";
      });
      await page.evaluate(async () => {
        await window.melodiousDesktop.hub.forgetHub();
        await window.melodiousDesktop.hub.openConnect();
        window.location.reload();
      });
      // Forgotten hub = first-run state again: straight into the OOB wizard.
      await page.waitForSelector("#hubSetupWizard", { timeout: 10000 });
      assert.match(await page.textContent("#hubSetupWizard"), /Welcome to Melodious/);

      // IP disclosure is closed by default and #wizardHostInput starts blank
      assert.equal(
        await page.evaluate(() => document.getElementById("wizardIpDisclosure")?.open),
        false
      );
      assert.equal(await page.inputValue("#wizardHostInput"), "");

      // Typing an explicit IP inside the disclosure takes precedence, and clearing it resets confirmedHost
      await page.click("#wizardIpDisclosure > summary");
      await page.fill("#wizardHostInput", "192.168.0.235");
      await page.click("#wizardDetectBtn");
      await page.waitForSelector("#wizardResultCard", { timeout: 10000 });
      assert.equal(await page.inputValue("#wizardHostInput"), "192.168.0.235");
      await page.fill("#wizardHostInput", "");
      await page.click("#wizardIpDisclosure > summary");

      // Select "Already set up in the Harmony app" against a fresh hub -> plain-English notice -> Continue switches to Fresh
      await page.click("#wizardIntentProvisionedLabel");
      await page.click("#wizardDetectBtn");
      await page.waitForSelector("#wizardMismatchBanner", { timeout: 10000 });
      assert.match(
        await page.textContent("#wizardMismatchBanner"),
        /This hub doesn't have an existing setup/
      );
      await page.click("#wizardSwitchIntentBtn");
      await page.waitForSelector("#wizardToStep2Btn:not([disabled])", { timeout: 10000 });
      assert.equal(await page.locator("#wizardMismatchBanner").count(), 0);
      assert.match(
        await page.textContent("#wizardResultCard"),
        /Harmony Hub found over USB and ready for setup/
      );
      // Firmware is already 4.15.600 -> never show a firmware card!
      assert.equal(await page.locator("#wizardFirmwareUpdateScreen").count(), 0);
      assert.doesNotMatch(await page.textContent("#wizardResultCard"), /4\.15\.600/);
      if (wizShotsDir) {
        await page.screenshot({ path: path.join(wizShotsDir, "wiz-screen1-1280.png") });
      }

      // Screen 2: Connect Your Hub to Wi-Fi (auto-scans on entry, friendly signal label, no raw signal numbers)
      await page.click("#wizardToStep2Btn");
      await page.waitForSelector("#wizardStep2Wifi", { timeout: 10000 });
      assert.equal((await page.textContent("#connectAppbarStepNote")).trim(), "Step 2 of 3");
      await page.waitForSelector('[data-wifi-idx="0"]', { timeout: 10000 });
      const wifiRowText = await page.textContent('[data-wifi-idx="0"]');
      assert.match(wifiRowText, /Home24GHz/);
      assert.match(wifiRowText, /WPA2 · Strong/);
      assert.doesNotMatch(wifiRowText, /192/);

      await page.click('[data-wifi-idx="0"]');
      assert.equal(await page.inputValue("#wizardWifiSsidInput"), "Home24GHz");
      await page.fill("#wizardWifiPassInput", "TestPassphrase123");
      if (wizShotsDir) {
        await page.screenshot({ path: path.join(wizShotsDir, "wiz-screen2-1280.png") });
      }
      await page.click("#freshWifiConnectBtn");
      await page.waitForSelector("#wizardWifiConnectedNotice", { timeout: 10000 });
      assert.match(await page.textContent("#wizardWifiConnectedNotice"), /Connected to Home24GHz/);
      assert.match(await page.textContent("#wizardWifiConnectedNotice"), /127\.0\.0\.1/);

      // Screen 3: Install Melodious (Advanced options collapsed by default; 1 click runs full chain)
      await page.click("#wizardWifiContinueBtn");
      await page.waitForSelector("#wizardStep3Install", { timeout: 10000 });
      assert.equal((await page.textContent("#connectAppbarStepNote")).trim(), "Step 3 of 3");
      assert.equal(
        await page.evaluate(() => document.getElementById("wizardAdvancedOptions")?.open),
        false
      );
      await assertTroubleshootingHiddenFromDom();
      if (wizShotsDir) {
        await page.screenshot({ path: path.join(wizShotsDir, "wiz-screen3-1280.png") });
      }

      await page.click("#wizardAdvancedOptions > summary");
      await page.fill("#wizardCustomHubIdInput", "20264150");
      await page.click("#wizardInstallMelodiousBtn");

      // Screen 4: Automatically lands on Done ("Your Harmony Hub is ready!") with Open Melodious ->
      await page.waitForSelector("#wizardStep4DoneCard", { timeout: 10000 });
      if (wizShotsDir) {
        await page.screenshot({ path: path.join(wizShotsDir, "wiz-screen4-1280.png") });
      }
      assert.equal((await page.textContent("#connectAppbarStepNote")).trim(), "Done");
      assert.match(await page.textContent("#wizardStep3ConnectedCard"), /Connected · Melodious 2\.1\.0/);
      const checklistText = await page.textContent("#wizardPostInstallChecklist");
      assert.match(checklistText, /Add your TV and devices/);
      assert.match(checklistText, /Create an activity/);
      assert.match(checklistText, /Pair your remote in Settings → Remotes/);

      const recorded = await electronApp.evaluate(() => ({
        detectHosts: globalThis.__wizardDetectHosts,
        actions: globalThis.__wizardActionCalls,
        installs: globalThis.__wizardInstallCalls,
      }));
      assert.deepEqual(recorded.detectHosts, ["192.168.0.235", "", ""]);
      assert.deepEqual(
        recorded.actions.map((a) => a.action),
        [
          "usb-wifi-scan",
          "usb-wifi-connect",
          "usb-wifi-status",
          "usb-tde-enable",
          "usb-provision-local",
          "usb-seed-automation",
          "usb-root",
        ]
      );
      const wifiCall = recorded.actions.find((a) => a.action === "usb-wifi-connect");
      assert.equal(wifiCall.passwordValue, "TestPassphrase123");
      const provCall = recorded.actions.find((a) => a.action === "usb-provision-local");
      assert.equal(provCall.remoteId, 20264150);
      assert.equal(provCall.remoteIdType, "number");
      assert.deepEqual(recorded.installs, [
        {
          source: "latest",
          host: "127.0.0.1",
          hubId: 20264150,
          hubIdType: "number",
          preflightOnly: false,
          removeRootToolLeftovers: true,
          replaceStaleHostKey: true,
        },
      ]);

      await page.click("#wizardOpenHubBtn");
      await page.waitForSelector("#view-remote:not([hidden])", { timeout: 10000 });
      assert.equal(await page.title(), "Remote · Melodious");
    } finally {
      if (electronApp) {
        await electronApp.close();
      }
      simProc.kill();
      fs.rmSync(userDataDir, { recursive: true, force: true });
    }
  }
);

/* -- Remote background upload under the real desktop CSP -------------------
   The shell-e2e preview window above serves the UI without the packaged
   policy, which is how the blob: picker regression shipped: scheme.js
   allows img-src 'self' data: only, so a picked file loaded through
   URL.createObjectURL was blocked in every desktop app and every upload
   failed with "That file isn't a picture the browser can open." This test
   drives the main window (melodious://app, scheme.js CSP) against the sim:
   a valid PNG must reach framing, palette-encode and save; a noise PNG
   must reach the 32 KB size-limit refusal. It fails on the blob: picker. */

const PNG_CRC_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    table[n] = c >>> 0;
  }
  return table;
})();

function pngChunk(type, data) {
  const out = Buffer.alloc(12 + data.length);
  out.writeUInt32BE(data.length, 0);
  out.write(type, 4, "latin1");
  data.copy(out, 8);
  let crc = 0xffffffff;
  for (const byte of out.subarray(4, 8 + data.length)) {
    crc = PNG_CRC_TABLE[(crc ^ byte) & 0xff] ^ (crc >>> 8);
  }
  out.writeUInt32BE((crc ^ 0xffffffff) >>> 0, 8 + data.length);
  return out;
}

function makePng(width, height, pixel) {
  const raw = Buffer.alloc(height * (1 + width * 4));
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const at = y * (1 + width * 4) + 1 + x * 4;
      const [r, g, b] = pixel(x, y);
      raw[at] = r;
      raw[at + 1] = g;
      raw[at + 2] = b;
      raw[at + 3] = 255;
    }
  }
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8;
  ihdr[9] = 6;
  return Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    pngChunk("IHDR", ihdr),
    pngChunk("IDAT", deflateSync(raw)),
    pngChunk("IEND", Buffer.alloc(0)),
  ]);
}

test("remote background upload works under the desktop CSP", { timeout: 240_000 }, async () => {
  const bgSimPort = SIM_PORT + 23;
  const userDataDir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-bg-e2e-userdata-"));
  const shotsDir =
    process.env.MELODIOUS_E2E_SCREENSHOT_DIR ||
    fs.mkdtempSync(path.join(os.tmpdir(), "melodious-bg-e2e-shots-"));
  fs.mkdirSync(shotsDir, { recursive: true });
  const simProc = spawn(
    process.execPath,
    [path.join(REPO_ROOT, "tools/webui-sim/server.mjs")],
    { env: { ...process.env, PORT: String(bgSimPort) }, stdio: "ignore" }
  );
  let electronApp = null;
  const backgroundOf = async () => {
    const reply = await (await fetch(`http://127.0.0.1:${bgSimPort}/api/remote-background`)).json();
    const setting = (name) => reply.settings.Settings.find((s) => s.Name === name);
    return {
      current: setting("BackgroundImage").Values[0] ?? "",
      isDefault: setting("BackgroundImage").Values[0] === setting("BackgroundImage").DefaultValue,
      pictures: setting("UserImages").Values,
    };
  };
  try {
    await waitForHttp(`http://127.0.0.1:${bgSimPort}/api/system-status`);
    electronApp = await electron.launch({
      args: [DESKTOP_DIR],
      env: {
        ...process.env,
        MELODIOUS_E2E: "1",
        MELODIOUS_USER_DATA_DIR: userDataDir,
        // Land straight in the shell over the real melodious://app scheme,
        // whose CSP is buildCsp's — the policy the packaged app enforces.
        MELODIOUS_INITIAL_HOST: "127.0.0.1",
        MELODIOUS_INITIAL_PORT: String(bgSimPort),
      },
    });
    const page = await electronApp.firstWindow();
    const consoleErrors = [];
    page.on("console", (msg) => {
      if (msg.type() === "error") consoleErrors.push(msg.text());
    });
    await page.waitForSelector("#view-remote:not([hidden])", { timeout: 15000 });
    await page.evaluate(() => { window.location.hash = "#remotes"; });
    await page.waitForSelector("#view-remotes:not([hidden])", { timeout: 15000 });
    await page.getByRole("button", { name: /Choose picture/ }).waitFor({ timeout: 15000 });
    const fileInput = page.locator('#view-remotes input[type="file"]');

    // A valid PNG reaches framing, palette-encodes and saves on the hub.
    await fileInput.setInputFiles({
      name: "solid.png",
      mimeType: "image/png",
      buffer: makePng(64, 64, () => [37, 99, 168]),
    });
    await page.waitForSelector("canvas[data-bg-preview]", { timeout: 15000 });
    await page.screenshot({ path: path.join(shotsDir, "remote-background-framing.png") });
    await page.getByRole("button", { name: "Use as background" }).click();
    await page.waitForFunction(
      () => document.querySelector("#snackbars")?.textContent.includes("Saved on the hub"),
      null,
      { timeout: 30000 }
    );
    const saved = await backgroundOf();
    assert.equal(saved.isDefault, false, "the picked picture became the background");
    assert.deepEqual(saved.pictures, [saved.current]);
    await page.screenshot({ path: path.join(shotsDir, "remote-background-saved.png") });

    // A noise PNG reaches the palette size limit: refused in plain words,
    // and nothing more is stored. xorshift32 bytes, not an LCG's: the
    // LCG's output bytes are correlated enough that the palette encoder
    // squeezes the "noise" under the 32 KB cap and the save succeeds.
    let seed = 0x12345678;
    const noiseByte = () => {
      seed ^= seed << 13;
      seed ^= seed >>> 17;
      seed ^= seed << 5;
      seed >>>= 0;
      return (seed >>> 24) & 0xff;
    };
    await page.getByRole("button", { name: /Choose picture/ }).waitFor({ timeout: 15000 });
    await fileInput.setInputFiles({
      name: "noise.png",
      mimeType: "image/png",
      buffer: makePng(240, 320, () => [noiseByte(), noiseByte(), noiseByte()]),
    });
    await page.waitForSelector("canvas[data-bg-preview]", { timeout: 15000 });
    await page.getByRole("button", { name: "Use as background" }).click();
    await page.waitForFunction(
      () => document.querySelector("#snackbars")?.textContent.includes("too large for the remote"),
      null,
      { timeout: 60000 }
    );
    assert.deepEqual((await backgroundOf()).pictures, saved.pictures, "the refused picture was not stored");
    assert.deepEqual(
      consoleErrors.filter((t) => /Content Security Policy/.test(t) && /blob:/.test(t)),
      [],
      "no blob: image was blocked by the desktop CSP"
    );
  } finally {
    if (electronApp) {
      await electronApp.close().catch(() => {});
    }
    simProc.kill();
    fs.rmSync(userDataDir, { recursive: true, force: true });
    if (!process.env.MELODIOUS_E2E_SCREENSHOT_DIR) {
      fs.rmSync(shotsDir, { recursive: true, force: true });
    }
  }
});

// The advanced editor under the real melodious://app scheme and its CSP
// (#560, docs/ADVANCED_EDITOR_REBUILD.md §9.3). The sim fixture's activities
// name devices its truncated DeviceList omits, the real-world shape #565
// fixed: Save is blocked with the reason next to the button, and "Fix and
// save" lists each change before it removes them. Then: an edit on each tab,
// a 409 the editor rebases past, a conflict, the hub's busy answers (plain
// 503, writer-lock 503, reloading 500), a lost reply (504), Delete with its
// shortcut cleanup, and leaving with unsaved edits, picker changes included.
test("Advanced editor under the desktop CSP (#560)", { timeout: 240_000 }, async () => {
  const userDataDir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-e2e-560-"));
  const saveSimPort = SIM_PORT + 21;
  const simProc = spawn(
    process.execPath,
    [path.join(REPO_ROOT, "tools/webui-sim/server.mjs")],
    {
      env: { ...process.env, PORT: String(saveSimPort) },
      stdio: "ignore",
    }
  );
  let electronApp = null;
  const sim = `http://127.0.0.1:${saveSimPort}`;
  const config = async () => (await fetch(`${sim}/api/activity-config`)).json();
  const faults = (list) => fetch(`${sim}/api/sim/save-fault`, {
    method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ faults: list }),
  });
  try {
    await waitForHttp(`${sim}/api/system-status`);
    const before = (await config()).revision;
    electronApp = await electron.launch({
      args: [DESKTOP_DIR],
      env: {
        ...process.env,
        MELODIOUS_E2E: "1",
        MELODIOUS_USER_DATA_DIR: userDataDir,
        MELODIOUS_INITIAL_HOST: "127.0.0.1",
        MELODIOUS_INITIAL_PORT: String(saveSimPort),
      },
    });
    const page = await electronApp.firstWindow();
    const consoleErrors = [];
    page.on("console", (msg) => {
      if (msg.type() === "error") consoleErrors.push(msg.text());
    });
    await page.waitForSelector("#view-remote:not([hidden])", { timeout: 15000 });
    await page.setViewportSize({ width: 1280, height: 800 });
    await page.evaluate(() => { window.location.hash = "#editor"; });
    await page.waitForSelector("[data-ae-save]", { timeout: 15000 });

    const status = () => page.textContent("[data-status]");
    const settle = () => page.waitForFunction(
      () => !document.querySelector("[data-status]")?.className.includes("is-saving"), null, { timeout: 30000 });
    const save = async () => {
      await page.click("[data-ae-save]");
      await settle();
      return status();
    };
    // The status sits beside the Save button, inside the window.
    const statusBesideSave = () => page.evaluate(() => {
      const s = document.querySelector("[data-status]").getBoundingClientRect();
      const b = document.querySelector("[data-ae-save]").getBoundingClientRect();
      return s.top >= 0 && s.bottom <= innerHeight && Math.abs(s.top - b.top) < 120;
    });

    // 0. #546: nothing overflows sideways at phone, tablet and desktop widths
    // (scrollWidth <= clientWidth for the page and every element, on every tab).
    for (const width of [320, 390, 768, 1280]) {
      await page.setViewportSize({ width, height: 800 });
      for (const tab of ["setup", "buttons", "groups", "json"]) {
        await page.click(`.ae-tabs [data-tab=${tab}]`);
        const over = await page.evaluate(() => {
          const out = [];
          const doc = document.documentElement;
          if (doc.scrollWidth > doc.clientWidth) out.push(`page ${doc.scrollWidth} > ${doc.clientWidth}`);
          for (const el of document.querySelectorAll("#view-activities *")) {
            if (!el.clientWidth || ["auto", "scroll"].includes(getComputedStyle(el).overflowX)) continue;
            if (el.scrollWidth > el.clientWidth + 1) out.push(`${el.tagName.toLowerCase()}.${el.className} ${el.scrollWidth} > ${el.clientWidth}`);
          }
          return out;
        });
        assert.deepEqual(over, [], `${width} px, ${tab} tab`);
      }
    }
    await page.setViewportSize({ width: 1280, height: 800 });
    await page.click(".ae-tabs [data-tab=setup]");

    // 1. Blocked Save: the reason is next to the button, nothing reached the hub.
    assert.match(await save(), /Can't save yet: .*a device the hub no longer has/);
    assert.equal(await statusBesideSave(), true, "the reason is beside Save, in view");
    assert.equal((await config()).revision, before, "a blocked Save changes nothing on the hub");

    // 2. Fix and save lists what it changes, then saves.
    await page.click("[data-act=fixsave]");
    await page.waitForSelector("dialog .ae-changes li");
    assert.match(await page.textContent("dialog"), /Remove what names missing devices/);
    await page.click("dialog [data-answer=yes]");
    await page.waitForFunction(() => /Saved at/.test(document.querySelector("[data-status]")?.textContent ?? ""), null, { timeout: 30000 });
    const afterFix = await config();
    assert.notEqual(afterFix.revision, before, "Fix and save advances the hub revision");

    // 3. An edit on each tab, saved together.
    await page.fill("[data-field=name]", "Shield Desktop");
    await page.click("[data-role] [data-order=PowerOnOrder][data-dir='1']");
    await page.click("[data-tab=buttons]");
    await page.click('[data-button="0"] [data-press="ButtonLongPressAction"]');
    await page.waitForSelector("dialog.pick-sheet .pick-row");
    await page.locator("dialog.pick-sheet .pick-row:not(.is-current)").first().click();
    await page.click('dialog.pick-sheet [data-pick="done"]');
    await page.waitForFunction(() => !document.querySelector("dialog.pick-sheet"));
    await page.click("[data-tab=groups]");
    await page.click("[data-act=rebuildgroups]");
    await page.click("[data-tab=json]");
    const pane = page.locator('[data-json-text="activity"]');
    const json = JSON.parse(await pane.inputValue());
    json.DefaultChannel = "101";
    await pane.fill(JSON.stringify(json, null, 2));
    // Save straight after typing, without the pane losing focus (a keyboard
    // user, or a click inside the debounce): Save flushes first (review B5).
    await page.evaluate(() => document.querySelector("[data-ae-save]").click());
    await settle();
    assert.match(await status(), /Saved at/);
    const edited = (await config()).activityList.Activities.find((a) => a.Name === "Shield Desktop");
    assert.ok(edited, "the name was saved");
    assert.equal(edited.DefaultChannel, "101", "JSON typed just before Save was saved");

    // 4. Another client changed another activity: one rebase, saved, no conflict.
    await page.fill('[data-json-text="activity"]', JSON.stringify({ ...JSON.parse(await pane.inputValue()), DefaultChannel: "102" }, null, 2));
    await faults(["other"]);
    assert.match(await save(), /Saved at/);
    assert.ok((await config()).activityList.Activities.some((a) => /renamed elsewhere/.test(a.Name)), "their change survives");

    // 5. Another client changed this activity: a conflict with Keep mine.
    await page.fill('[data-json-text="activity"]', JSON.stringify({ ...JSON.parse(await pane.inputValue()), DefaultChannel: "103" }, null, 2));
    await faults(["same", "same"]);
    assert.match(await save(), /Another change to this activity reached the hub first/);
    await page.click("[data-act=keepmine]");
    await faults([]);
    assert.match(await save(), /Saved at/);

    // 6. The hub's busy answers keep the edits and say when to retry.
    for (const fault of ["busy", "locked", "reloading"]) {
      await page.click("[data-tab=setup]");
      await page.fill("[data-field=name]", `Shield ${fault}`);
      await faults([fault]);
      assert.match(await save(), /The hub is busy; try again in \d+ seconds/, fault);
      assert.equal(await page.inputValue("[data-field=name]"), `Shield ${fault}`, `${fault}: the edit stays`);
      assert.equal(await page.getAttribute("#view-activities", "data-dirty"), "true");
    }

    // 7. A lost reply (504) after the hub applied it: saved, not sent again.
    await faults(["lost"]);
    assert.match(await save(), /Saved \(the hub was slow to answer\)/);
    assert.ok((await config()).activityList.Activities.some((a) => a.Name === "Shield reloading"));

    // 8. Leaving with a picker change asks first; Cancel keeps the draft.
    await page.click("[data-tab=buttons]");
    await page.click('[data-button="0"] [data-press="ButtonDoublePressAction"]');
    await page.waitForSelector("dialog.pick-sheet .pick-row");
    await page.locator("dialog.pick-sheet .pick-row:not(.is-current)").nth(1).click();
    await page.click('dialog.pick-sheet [data-pick="done"]');
    await page.waitForFunction(() => document.querySelector("#view-activities")?.dataset.dirty === "true");
    await page.evaluate(() => { window.location.hash = "#remote"; });
    await page.waitForSelector("dialog.m-dialog");
    assert.match(await page.textContent("dialog.m-dialog"), /Discard your changes\?/);
    await page.click("dialog.m-dialog [data-answer='']");
    await page.waitForFunction(() => location.hash === "#editor");
    assert.equal(await page.getAttribute("#view-activities", "data-dirty"), "true", "the picker change is still there");
    await page.evaluate(() => { window.location.hash = "#remote"; });
    await page.click("dialog.m-dialog [data-answer=yes]");
    await page.waitForSelector("#view-remote:not([hidden])");

    // 9. Delete clears the root map's shortcut to it (list and confirm).
    await page.evaluate(() => { window.location.hash = "#editor"; });
    await page.waitForSelector("[data-ae-save]");
    const victim = (await config()).activityList.Activities.at(-1);
    await page.click(`[data-select="${victim["Id-"]}"]`);
    await page.click("[data-act=more]");
    await page.click('[data-menu-item="del"]');
    await page.waitForSelector("dialog.m-dialog");
    await page.click("dialog.m-dialog [data-answer=yes]");
    await page.waitForFunction((id) => !document.querySelector(`[data-select="${id}"]`), victim["Id-"], { timeout: 30000 });
    const afterDelete = await config();
    assert.equal(afterDelete.activityList.Activities.some((a) => a["Id-"] === victim["Id-"]), false);
    assert.equal(JSON.stringify(afterDelete.mapList).includes(`"ActivityId-":${victim["Id-"]}`), false);

    assert.deepEqual(
      consoleErrors.filter((t) => /Content Security Policy/.test(t)),
      [],
      "no request was blocked by the desktop CSP"
    );
  } finally {
    if (electronApp) {
      await electronApp.close().catch(() => {});
    }
    simProc.kill();
    fs.rmSync(userDataDir, { recursive: true, force: true });
  }
});
