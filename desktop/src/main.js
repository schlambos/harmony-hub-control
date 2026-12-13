"use strict";

const crypto = require("node:crypto");
const os = require("node:os");
const path = require("node:path");
const {
  app,
  BrowserWindow,
  Menu,
  dialog,
  ipcMain,
  protocol,
  safeStorage,
  session,
  shell,
} = require("electron");
const {
  DEFAULT_CLIENT_ID,
  basicAuthHeader,
  createSettingsStore,
  normalizeHost,
  normalizePort,
} = require("./settings");
const { discoverHubs, fetchHubId, probeHub, findMovedHub } = require("./discovery");
const { createSchemeHandler } = require("./scheme");
const {
  attachSessionSecurity,
  attachWindowSecurity,
  isTrustedIpcSender,
} = require("./security");
const { createCatalogService } = require("./catalog/client");
const { runSignInWindow } = require("./catalog/signin-window");
const { registerCatalogIpcHandlers } = require("./ipc");
const {
  createUpdateChecker,
  createUpdateStore,
  fetchHubVersion,
  isGitHubUrl,
  osLabel,
  releaseVersionLabel,
} = require("./updates");
const {
  bundlePathFromExec,
  cleanupStages,
  installLocationProblem,
  prepareUpdate,
  swapInto,
} = require("./self-update");
const { findHubKey, readLocalHubZip, updateHub } = require("./hub-update");
const { plainErrorDetail } = require("./plain-errors");
const { reinstallHub } = require("./hub-reinstall");
const {
  classifyHubSignals,
  detectAndClassify,
  installFreshHub,
  isWizardDevAvailable,
  registerWizardIpcHandlers,
  runUsbProbe,
  runWizardAction,
} = require("./wizard");

// Test hooks (stand-in safeStorage, stub catalog) exist only when running from
// source; a packaged app ignores MELODIOUS_E2E.
const E2E = process.env.MELODIOUS_E2E === "1" && !app.isPackaged;
if (E2E) {
  globalThis.__melodiousClassifyHubSignals = classifyHubSignals;
}
// Test runs (packaged ones too) never ask about update checks or call GitHub.
const UPDATE_PROMPTS = process.env.MELODIOUS_E2E !== "1";
const UPDATE_SCHEDULE_MS = 60 * 60 * 1000;

if (process.env.MELODIOUS_USER_DATA_DIR) {
  app.setPath("userData", process.env.MELODIOUS_USER_DATA_DIR);
}

protocol.registerSchemesAsPrivileged([
  {
    scheme: "melodious",
    privileges: {
      standard: true,
      secure: true,
      supportFetchAPI: true,
      corsEnabled: true,
      stream: true,
    },
  },
]);

function createE2eSafeStorage() {
  const key = crypto
    .createHash("sha256")
    .update("melodious-e2e-safe-storage-key")
    .digest();
  return {
    isEncryptionAvailable() {
      return process.env.MELODIOUS_E2E_NO_SAFESTORAGE !== "1";
    },
    encryptString(plainText) {
      const iv = crypto.randomBytes(12);
      const cipher = crypto.createCipheriv("aes-256-gcm", key, iv);
      const enc = Buffer.concat([
        cipher.update(String(plainText), "utf8"),
        cipher.final(),
      ]);
      const tag = cipher.getAuthTag();
      return Buffer.concat([iv, tag, enc]);
    },
    decryptString(buffer) {
      const buf = Buffer.isBuffer(buffer) ? buffer : Buffer.from(buffer);
      const iv = buf.subarray(0, 12);
      const tag = buf.subarray(12, 28);
      const enc = buf.subarray(28);
      const decipher = crypto.createDecipheriv("aes-256-gcm", key, iv);
      decipher.setAuthTag(tag);
      return Buffer.concat([decipher.update(enc), decipher.final()]).toString(
        "utf8"
      );
    },
  };
}

let mainWindow = null;
let settingsStore = null;
let catalogService = null;
let pageMode = "connect";
let lastUnreachableError = null;
let hubReachability = {};
let updateChecker = null;
let updateStore = null;
let installingUpdate = false;
let updatingHub = false;

function getActiveCatalogService() {
  return (E2E && globalThis.__melodiousCatalogService) || catalogService;
}

function getWizardDevAvailable() {
  if (E2E && typeof globalThis.__melodiousWizardAvailable === "boolean") {
    return globalThis.__melodiousWizardAvailable;
  }
  return isWizardDevAvailable({
    isPackaged: app.isPackaged,
    platform: process.platform,
    resourcesPath: process.resourcesPath,
  });
}

function openSettingsPage() {
  pageMode = "settings";
  if (mainWindow && !mainWindow.isDestroyed()) {
    mainWindow.webContents.reloadIgnoringCache();
  }
}

function openWizardPage() {
  if (!getWizardDevAvailable()) return;
  pageMode = "wizard";
  if (mainWindow && !mainWindow.isDestroyed()) {
    mainWindow.loadURL("melodious://app/");
  }
}

function buildAppMenu() {
  const isMac = process.platform === "darwin";
  const template = [
    ...(isMac
      ? [
          {
            label: app.name,
            submenu: [
              { role: "about" },
              {
                label: "Check for Updates…",
                click: () => checkForUpdatesNow(),
              },
              {
                label: "Reinstall / Repair Hub Software…",
                click: () => reinstallHubFlow(),
              },
              { type: "separator" },
              {
                label: "Settings…",
                accelerator: "CmdOrCtrl+,",
                click: () => openSettingsPage(),
              },
              ...(getWizardDevAvailable()
                ? [
                    {
                      label: "Set Up a New Harmony Hub…",
                      click: () => openWizardPage(),
                    },
                  ]
                : []),
              { type: "separator" },
              { role: "services" },
              { type: "separator" },
              { role: "hide" },
              { role: "hideOthers" },
              { role: "unhide" },
              { type: "separator" },
              { role: "quit" },
            ],
          },
        ]
      : [
          // Windows/Linux have no app menu: Settings and setup live here.
          {
            label: "File",
            submenu: [
              {
                label: "Settings…",
                accelerator: "CmdOrCtrl+,",
                click: () => openSettingsPage(),
              },
              ...(getWizardDevAvailable()
                ? [{ label: "Set Up a New Harmony Hub…", click: () => openWizardPage() }]
                : []),
              {
                label: "Check for Updates…",
                click: () => checkForUpdatesNow(),
              },
              {
                label: "Reinstall / Repair Hub Software…",
                click: () => reinstallHubFlow(),
              },
              { type: "separator" },
              { role: "quit" },
            ],
          },
        ]),
    {
      label: "Edit",
      submenu: [
        { role: "undo" },
        { role: "redo" },
        { type: "separator" },
        { role: "cut" },
        { role: "copy" },
        { role: "paste" },
        { role: "selectAll" },
      ],
    },
    {
      label: "View",
      submenu: [
        { role: "reload" },
        { type: "separator" },
        { role: "resetZoom" },
        { role: "zoomIn" },
        { role: "zoomOut" },
        { type: "separator" },
        { role: "togglefullscreen" },
        { type: "separator" },
        {
          label: "Developer Tools",
          accelerator: isMac ? "Alt+Command+I" : "Ctrl+Shift+I",
          click: () => {
            if (mainWindow && !mainWindow.isDestroyed()) {
              mainWindow.webContents.toggleDevTools();
            }
          },
        },
      ],
    },
    {
      label: "Window",
      submenu: [
        { role: "minimize" },
        ...(isMac ? [{ role: "zoom" }, { type: "separator" }, { role: "front" }] : [{ role: "close" }]),
      ],
    },
  ];
  return Menu.buildFromTemplate(template);
}

/* ---- update notices ------------------------------------------------- */

function openReleasePage(url) {
  if (!isGitHubUrl(url)) return false;
  shell.openExternal(url);
  return true;
}

function updateDialogParent() {
  return mainWindow && !mainWindow.isDestroyed() ? mainWindow : undefined;
}

async function showMessage(options) {
  const parent = updateDialogParent();
  return parent ? dialog.showMessageBox(parent, options) : dialog.showMessageBox(options);
}

async function askAboutUpdateChecks() {
  const { response } = await showMessage({
    type: "question",
    message: "Check for updates?",
    detail:
      "Melodious can ask GitHub once a day whether a newer version is out. " +
      "GitHub sees your IP address and this app's version; nothing about your hub or devices is sent. " +
      `Nothing downloads unless you choose to. You can change this later in Settings… (in the ${process.platform === "darwin" ? "Melodious" : "File"} menu of this app).`,
    buttons: ["Check daily", "Not now"],
    defaultId: 0,
    cancelId: 1,
  });
  updateChecker.setEnabled(response === 0);
}

/** Tell the user about a check. Scheduled checks speak only about versions
    they haven't dismissed; a manual check always answers. */
async function announceUpdate(result, { manual }) {
  const hubLine = result.hubNote ? `\n\n${result.hubNote}` : "";
  if (result.app && (manual || result.app.version !== result.dismissed)) {
    const { response } = await showMessage({
      type: "info",
      message: `Melodious ${releaseVersionLabel(result.app)} is available`,
      detail:
        `You have ${result.appVersion}. Install and Restart downloads it from GitHub, checks it, ` +
        `replaces this app and opens the new version.${hubLine}`,
      buttons: ["Install and Restart", "Release Page", "Later"],
      defaultId: 0,
      cancelId: 2,
    });
    if (response === 0) await installAppUpdate(result.app);
    else if (response === 1) openReleasePage(result.app.url);
    else updateChecker.dismiss(result.app.version);
    return;
  }
  const hubVersion = result.latestHub?.version || "";
  if (result.hubNote && (manual || updateStore.read().dismissedHub !== hubVersion)) {
    const { response } = await showMessage({
      type: "info",
      message: `Hub software ${releaseVersionLabel(result.latestHub)} is available`,
      detail: `${result.hubNote} Melodious can update the hub for you over SSH, the way the installer does.`,
      buttons: ["Update Hub…", "Release Page", "Later"],
      defaultId: 0,
      cancelId: 2,
    });
    if (response === 0) await updateHubFlow(result.latestHub);
    else if (response === 1) openReleasePage(result.latestHub.url);
    else updateStore.write({ dismissedHub: hubVersion });
    return;
  }
  if (!manual) return;
  if (result.state === "rate-limited") {
    const when = new Date(result.until).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
    await showMessage({ type: "warning", message: "Couldn't check for updates", detail: `GitHub is limiting requests from this network. Try again after ${when}.` });
  } else if (result.state === "error") {
    await showMessage({ type: "warning", message: "Couldn't check for updates", detail: result.error });
  } else {
    await showMessage({ type: "info", message: "Melodious is up to date", detail: `You have ${result.appVersion}, the newest version.` });
  }
}

function setDockProgress(value) {
  if (mainWindow && !mainWindow.isDestroyed()) mainWindow.setProgressBar(value);
}

/** Replace this app with `release` from GitHub and relaunch; on any failure the app is unchanged. */
async function installAppUpdate(release) {
  if (installingUpdate || !release) return { ok: false };
  const appPath = bundlePathFromExec(process.execPath);
  // Replacing itself is built for the Mac app bundle only.
  const problem = process.platform === "darwin"
    ? installLocationProblem(appPath, { packaged: app.isPackaged })
    : "On Windows, Melodious doesn't replace itself yet. Download the new version from the release page and run it.";
  if (problem) {
    const { response } = await showMessage({
      type: "warning",
      message: "Melodious can't update itself here",
      detail: problem,
      buttons: ["Open Release Page", "OK"],
      defaultId: 0,
      cancelId: 1,
    });
    if (response === 0) openReleasePage(release.url);
    return { ok: false, error: problem };
  }
  installingUpdate = true;
  setDockProgress(2); // indeterminate until the size is known
  try {
    const { stageDir, newApp } = await prepareUpdate({
      release,
      arch: process.arch,
      appPath,
      userAgent: `Melodious/${app.getVersion()} (${osLabel()})`,
      onProgress: (done, total) => {
        if (total > 0) setDockProgress(done / total);
      },
    });
    swapInto({ appPath, newApp, stageDir });
    app.relaunch();
    app.exit(0);
    return { ok: true };
  } catch (err) {
    setDockProgress(-1);
    await showMessage({
      type: "warning",
      message: "The update didn't install",
      detail: `${err?.message || err} Melodious is unchanged.`,
    });
    return { ok: false, error: err?.message || String(err) };
  } finally {
    installingUpdate = false;
  }
}

function sendHubStep(text) {
  if (mainWindow && !mainWindow.isDestroyed()) mainWindow.webContents.send("desktop:hub-update-step", { text });
}

/** The installer's hub SSH key, or null after telling the user where it belongs. */
async function hubKeyOrExplain() {
  const keyPath = findHubKey();
  if (!keyPath) {
    await showMessage({
      type: "warning",
      message: "Melodious needs your hub's SSH key",
      detail:
        "Updating the hub uses the same SSH key as the installer: ~/.ssh/harmony_owner_…, created when the hub was rooted. " +
        `Put it in ${path.join(os.homedir(), ".ssh")} on this computer, or run the installer from the release page instead.`,
    });
  }
  return keyPath;
}

/** Update the hub over SSH with the installer's key; explains every outcome in a dialog. */
async function updateHubFlow(release) {
  if (updatingHub || !release) return { ok: false };
  const hub = settingsStore.getHub();
  if (!hub) return { ok: false, error: "No hub is set up in this app." };
  const keyPath = await hubKeyOrExplain();
  if (!keyPath) return { ok: false, error: "no key" };
  const { response } = await showMessage({
    type: "question",
    message: `Update the hub to Melodious ${releaseVersionLabel(release)}?`,
    detail:
      `Melodious downloads the hub software from GitHub, checks it, and installs it on ${hub.host} over SSH with ` +
      `${keyPath.replace(os.homedir(), "~")}, the way the installer does. Remotes and activities ` +
      "pause for about a minute while the hub restarts. If anything goes wrong, the hub keeps its current software. " +
      "Keep the hub plugged in.",
    buttons: ["Update Hub", "Cancel"],
    defaultId: 0,
    cancelId: 1,
  });
  if (response !== 0) return { ok: false, cancelled: true };
  updatingHub = true;
  setDockProgress(2);
  try {
    const result = await updateHub({
      release,
      host: hub.host,
      httpPort: hub.port,
      authHeader: settingsStore.getHubAuthHeader(),
      keyPath,
      userAgent: `Melodious/${app.getVersion()} (${osLabel()})`,
      onStep: sendHubStep,
    });
    sendHubStep("");
    await showMessage({
      type: result.ok ? "info" : "warning",
      message: result.ok ? (result.alreadyCurrent ? "The hub is up to date" : "The hub was updated") : "Check the hub",
      detail: plainErrorDetail(result.message),
    });
    return result;
  } catch (err) {
    sendHubStep("");
    await showMessage({ type: "warning", message: "The hub wasn't updated", detail: plainErrorDetail(err?.message || String(err)) });
    return { ok: false, error: err?.message || String(err) };
  } finally {
    updatingHub = false;
    setDockProgress(-1);
  }
}

/** Reinstall or repair the hub's software from a source the user picks, whatever version the hub reports. */
async function reinstallHubFlow() {
  if (updatingHub) return { ok: false };
  const hub = settingsStore.getHub();
  if (!hub) {
    await showMessage({ type: "info", message: "No hub is connected", detail: "Connect to your hub first, then try again." });
    return { ok: false, error: "No hub is set up in this app." };
  }
  updatingHub = true;
  try {
    const keyPath = await hubKeyOrExplain();
    if (!keyPath) return { ok: false, error: "no key" };
    const authHeader = settingsStore.getHubAuthHeader();
    return await reinstallHub({
      hub,
      appVersion: app.getVersion(),
      keyPath,
      keyLabel: keyPath.replace(os.homedir(), "~"),
      getHubVersion: () => fetchHubVersion({ host: hub.host, port: hub.port, authHeader }),
      getLatestRelease: async () => {
        const checked = await updateChecker.check();
        const error = checked.state === "rate-limited"
          ? "GitHub is limiting requests from this network. Try again later."
          : checked.state === "error" ? checked.error : "";
        return { release: checked.latestHub, error };
      },
      pickZip: async () => {
        const options = {
          title: "Choose a hub zip",
          buttonLabel: "Choose",
          properties: ["openFile"],
          filters: [{ name: "Melodious hub zip", extensions: ["zip"] }],
        };
        const parent = updateDialogParent();
        const picked = await (parent ? dialog.showOpenDialog(parent, options) : dialog.showOpenDialog(options));
        return picked.canceled ? null : picked.filePaths[0] || null;
      },
      readZip: readLocalHubZip,
      update: (options) =>
        updateHub({
          ...options,
          host: hub.host,
          httpPort: hub.port,
          authHeader,
          keyPath,
          userAgent: `Melodious/${app.getVersion()} (${osLabel()})`,
          onStep: sendHubStep,
        }),
      showMessage,
      onStart: () => {
        setDockProgress(2);
        // The desktop Settings window's Updates section shows the progress.
        if (pageMode !== "settings") openSettingsPage();
      },
    });
  } finally {
    sendHubStep("");
    updatingHub = false;
    setDockProgress(-1);
  }
}

async function checkForUpdatesNow() {
  const result = await updateChecker.check();
  await announceUpdate(result, { manual: true });
  return result;
}

async function runScheduledUpdateCheck() {
  if (!updateChecker.isDue()) return;
  const result = await updateChecker.check();
  await announceUpdate(result, { manual: false });
}

function startUpdateSchedule() {
  if (!UPDATE_PROMPTS) return;
  setTimeout(async () => {
    try {
      if (updateStore.read().checks === null) await askAboutUpdateChecks();
      await runScheduledUpdateCheck();
    } catch (err) {
      console.error("update check failed:", err?.message || err);
    }
  }, 4000);
  setInterval(() => {
    runScheduledUpdateCheck().catch((err) => console.error("update check failed:", err?.message || err));
  }, UPDATE_SCHEDULE_MS);
}

function registerIpcHandlers() {
  const checkSender = (event) => {
    if (!isTrustedIpcSender(event, mainWindow)) {
      throw new Error("Untrusted IPC sender");
    }
  };

  ipcMain.handle("desktop:get-state", async (event) => {
    checkSender(event);
    const hub = settingsStore.getHub();
    const activeHub = settingsStore.getActiveHub();
    const hubAuth = activeHub ? settingsStore.getHubAuth(activeHub) : null;
    const settings = settingsStore.getSettings();
    const catSvc = getActiveCatalogService();
    const catStatus = catSvc ? await catSvc.status() : { signedIn: false };
    return {
      mode: pageMode,
      platform: process.platform,
      e2e: process.env.MELODIOUS_E2E === "1",
      wizardDevAvailable: getWizardDevAvailable(),
      hub,
      hubs: settingsStore.listHubs(),
      activeHubId: settingsStore.getActiveHubId(),
      activeHub,
      hasHubAuth: Boolean(hubAuth?.header),
      hubUsername: hubAuth?.username || "",
      logitechSignedIn: Boolean(catStatus?.signedIn),
      encryptionAvailable: settingsStore.isEncryptionAvailable(),
      clientId: settings.clientId,
      defaultClientId: DEFAULT_CLIENT_ID,
      unreachableError: lastUnreachableError,
      hubReachability,
    };
  });

  ipcMain.handle("desktop:list-hubs", async (event) => {
    checkSender(event);
    return {
      hubs: settingsStore.listHubs(),
      activeHubId: settingsStore.getActiveHubId(),
      reachability: hubReachability,
    };
  });

  ipcMain.handle("desktop:suggest-hub-name", async (event) => {
    checkSender(event);
    return { name: settingsStore.suggestHubName() };
  });

  ipcMain.handle("desktop:switch-hub", async (event, args = {}) => {
    checkSender(event);
    const id = String(args.id ?? "");
    let hub;
    try {
      hub = settingsStore.setActiveHub(id);
    } catch (err) {
      return { ok: false, error: err?.message || "That hub is no longer remembered." };
    }
    lastUnreachableError = null;
    pageMode = "shell";
    return { ok: true, hub };
  });

  ipcMain.handle("desktop:rename-hub", async (event, args = {}) => {
    checkSender(event);
    try {
      const hub = settingsStore.renameHub(String(args.id ?? ""), String(args.name ?? ""));
      return { ok: true, hub };
    } catch (err) {
      return { ok: false, error: err?.message || "Could not rename that hub." };
    }
  });

  ipcMain.handle("desktop:remove-hub", async (event, args = {}) => {
    checkSender(event);
    try {
      const result = settingsStore.removeHub(String(args.id ?? ""));
      if (result.active === null) pageMode = "connect";
      return { ok: true, ...result };
    } catch (err) {
      return { ok: false, error: err?.message || "Could not remove that hub." };
    }
  });

  ipcMain.handle("desktop:confirm-hub-switch", async (event, args = {}) => {
    checkSender(event);
    if (!args.dirty) return { ok: true };
    const active = settingsStore.getActiveHub();
    const name = active?.name || "this hub";
    const { response } = await showMessage({
      type: "question",
      message: `You have unsaved changes on ${name}. Discard them and switch?`,
      buttons: ["Discard and switch", "Cancel"],
      defaultId: 1,
      cancelId: 1,
    });
    return { ok: response === 0 };
  });

  ipcMain.handle("desktop:discover-hubs", async (event) => {
    checkSender(event);
    if (process.env.MELODIOUS_E2E === "1") return [];
    const found = await discoverHubs({
      // Discovery probes are anonymous. A saved credential is only offered
      // to the remembered hub at that same address, never to every device
      // that answers SSDP on the network.
      authHeaderFor: (candidate) => settingsStore.getHubAuthHeader(candidate),
    });
    // Remembered hubs on other subnets or custom ports never appear via
    // SSDP, so probe them at their own addresses (with only their own
    // credential) to learn online/offline for the switcher.
    const remembered = settingsStore.listHubs();
    const onlineAddrs = new Set(found.map((f) => `${f.host}:${f.port || f.webUiPort || 8080}`));
    await Promise.all(
      remembered
        .filter((h) => !onlineAddrs.has(`${h.host}:${h.port}`))
        .map(async (h) => {
          const probed = await probeHub({
            host: h.host,
            port: h.port,
            authHeader: settingsStore.getHubAuthHeader(h),
          });
          if (probed) onlineAddrs.add(`${h.host}:${h.port}`);
        })
    );
    // A known hub that moved address (DHCP, Wi-Fi→Ethernet #563) answers
    // at a new host:port. Match it by Hub ID and update the remembered
    // address in place, never duplicate — and never substitute a
    // different hub for one that is simply offline.
    const idByHost = new Map();
    const fetchIdOnce = async ({ host }) => {
      if (!idByHost.has(host)) idByHost.set(host, await fetchHubId({ host }));
      return idByHost.get(host);
    };
    await Promise.all(
      remembered.map(async (h) => {
        if (h.hubId) {
          const moved = await findMovedHub(h, found, fetchIdOnce);
          if (moved) {
            settingsStore.setHub({ host: moved.host, port: moved.port, hubId: moved.hubId, id: h.id, activate: false });
            onlineAddrs.add(`${moved.host}:${moved.port}`);
          }
        } else if (onlineAddrs.has(`${h.host}:${h.port}`)) {
          // Learn the stable Hub ID while the hub answers at its saved
          // address, so a later move can be recognised (#563).
          const hubId = await fetchIdOnce({ host: h.host });
          if (hubId) {
            settingsStore.setHub({ host: h.host, port: h.port, hubId, id: h.id, activate: false });
          }
        }
      })
    );
    // Last-known reachability for the shell switcher and the Your hubs list.
    const next = {};
    for (const h of settingsStore.listHubs()) {
      next[h.id] = { online: onlineAddrs.has(`${h.host}:${h.port}`), at: Date.now() };
    }
    hubReachability = next;
    return found;
  });

  ipcMain.handle("desktop:connect-hub", async (event, args = {}) => {
    checkSender(event);
    let host;
    let port;
    try {
      host = normalizeHost(args.host);
      port = normalizePort(args.port);
    } catch (err) {
      return {
        ok: false,
        authRequired: false,
        error: err?.message || "Invalid hub address.",
      };
    }
    if (!host) {
      return {
        ok: false,
        authRequired: false,
        error: "Enter your hub's IP address or hostname.",
      };
    }

    const username = String(args.username ?? "").trim();
    const password = String(args.password ?? "");
    const name = String(args.name ?? "").trim();
    const hubId = String(args.hubId ?? "").trim();
    const id = String(args.id ?? "").trim();

    const remembered = settingsStore.listHubs();
    let existing = null;
    if (id) existing = remembered.find((h) => h.id === id) || null;
    if (!existing && hubId) existing = remembered.find((h) => h.hubId === hubId) || null;
    if (!existing) {
      existing = remembered.find((h) => h.host === host && h.port === port) || null;
    }

    let authHeader = null;
    if (username || password) {
      try {
        authHeader = basicAuthHeader(username, password);
      } catch (err) {
        return {
          ok: false,
          authRequired: true,
          error: err?.message || "Invalid username or password.",
        };
      }
    } else {
      const authTarget = existing
        ? { host, port, hubId: existing.hubId || hubId }
        : { host, port, hubId };
      authHeader = settingsStore.getHubAuthHeader(authTarget);
      if (!authHeader && hubId && !existing) {
        // A known hub may have moved address via DHCP; find its credential by hubId.
        const byHubId = settingsStore.listHubs().find((h) => h.hubId === hubId);
        if (byHubId) authHeader = settingsStore.getHubAuthHeader(byHubId);
      }
    }

    const probed = await probeHub({ host, port, authHeader });
    if (!probed) {
      return {
        ok: false,
        authRequired: false,
        error: `Can't reach a Melodious hub at ${host}:${port}.`,
      };
    }
    if (probed.authRequired) {
      return {
        ok: false,
        authRequired: true,
        host,
        port,
        error:
          username || password
            ? "The hub rejected that username or password."
            : "This hub requires a username and password.",
      };
    }

    // The hub may know its own stable id (hubId). Prefer an explicitly
    // supplied one, else look it up so DHCP moves don't create duplicates.
    let resolvedHubId = hubId;
    if (!resolvedHubId) {
      resolvedHubId = await fetchHubId({ host, hbusPort: Number(args.hbusPort) || 8088 });
    }
    const hadAnyHub = remembered.length > 0;
    let result;
    try {
      result = settingsStore.setHub({
        host,
        port,
        hubId: resolvedHubId,
        id: existing?.id || "",
        name,
        activate: true,
      });
    } catch (err) {
      return { ok: false, authRequired: false, error: err?.message || "Could not remember this hub." };
    }
    if (username && password) {
      settingsStore.setHubAuth({
        username,
        password,
        host,
        port,
        hubId: resolvedHubId,
        id: result.hub.id,
      });
    }
    lastUnreachableError = null;
    pageMode = "shell";
    return {
      ok: true,
      connected: true,
      hub: result.hub,
      added: result.added,
      suggestedName: result.suggestedName || null,
      shouldNameHub: hadAnyHub && result.added && !name,
      firmware: probed.firmware,
    };
  });

  ipcMain.handle("desktop:save-hub-auth", (event, args = {}) => {
    checkSender(event);
    try {
      const res = settingsStore.setHubAuth({
        username: args.username,
        password: args.password,
        id: args.id,
        host: args.host,
        port: args.port,
        hubId: args.hubId,
      });
      return { ok: true, stored: res.stored };
    } catch (err) {
      return { ok: false, error: err?.message || "Invalid username or password." };
    }
  });

  ipcMain.handle("desktop:clear-hub-auth", (event, args = {}) => {
    checkSender(event);
    settingsStore.clearHubAuth(
      args && (args.id || args.host)
        ? { id: args.id, host: args.host, port: args.port, hubId: args.hubId }
        : null
    );
    return { ok: true };
  });

  ipcMain.handle("desktop:forget-hub", (event, args = {}) => {
    checkSender(event);
    const id = String(args.id ?? "");
    if (id) {
      const result = settingsStore.removeHub(id);
      if (result.active === null) pageMode = "connect";
      lastUnreachableError = null;
      return { ok: true, ...result };
    }
    const result = settingsStore.clearHub();
    lastUnreachableError = null;
    pageMode = result && result.active ? "shell" : "connect";
    return { ok: true, ...result };
  });

  ipcMain.handle("desktop:save-client-id", async (event, args = {}) => {
    checkSender(event);
    try {
      const before = settingsStore.getSettings().effectiveClientId;
      const clientId = settingsStore.setClientId(args.clientId);
      if (before !== settingsStore.getSettings().effectiveClientId) await getActiveCatalogService().signOut();
      return { ok: true, clientId };
    } catch (err) {
      return { ok: false, error: err?.message || "Invalid client_id." };
    }
  });

  ipcMain.handle("desktop:open-shell", (event) => {
    checkSender(event);
    if (settingsStore.getHub()) {
      pageMode = "shell";
    }
    return { ok: true, mode: pageMode };
  });

  ipcMain.handle("desktop:open-connect", (event) => {
    checkSender(event);
    pageMode = "connect";
    return { ok: true, mode: pageMode };
  });

  ipcMain.handle("desktop:open-settings", (event) => {
    checkSender(event);
    pageMode = "settings";
    return { ok: true, mode: pageMode };
  });

  ipcMain.handle("desktop:open-wizard", (event) => {
    checkSender(event);
    if (!getWizardDevAvailable()) {
      return { ok: false, mode: pageMode };
    }
    pageMode = "wizard";
    return { ok: true, mode: pageMode };
  });

  ipcMain.handle("desktop:updates-get", async (event) => {
    checkSender(event);
    return updateChecker.status();
  });

  ipcMain.handle("desktop:updates-set-enabled", (event, args = {}) => {
    checkSender(event);
    updateChecker.setEnabled(Boolean(args.enabled));
    return { ok: true };
  });

  ipcMain.handle("desktop:updates-set-release-candidates", (event, args = {}) => {
    checkSender(event);
    updateChecker.setReleaseCandidates(args.enabled);
    return { ok: true };
  });

  ipcMain.handle("desktop:updates-check", async (event) => {
    checkSender(event);
    return updateChecker.check();
  });

  ipcMain.handle("desktop:updates-install", async (event) => {
    checkSender(event);
    const status = await updateChecker.status();
    return installAppUpdate(status.app);
  });

  ipcMain.handle("desktop:updates-update-hub", async (event) => {
    checkSender(event);
    const status = await updateChecker.status();
    return updateHubFlow(status.latestHub);
  });

  ipcMain.handle("desktop:updates-reinstall-hub", async (event) => {
    checkSender(event);
    return reinstallHubFlow();
  });

  ipcMain.handle("desktop:updates-open-release", (event, args = {}) => {
    checkSender(event);
    return { ok: openReleasePage(args.url) };
  });

  registerCatalogIpcHandlers({
    ipcMain,
    getMainWindow: () => mainWindow,
    getCatalogService: () => getActiveCatalogService(),
  });

  registerWizardIpcHandlers({
    ipcMain,
    getMainWindow: () => mainWindow,
    getSavedAuthHeader: (hub) => settingsStore.getHubAuthHeader(hub),
    isWizardAvailable: () => getWizardDevAvailable(),
    appVersion: app.getVersion(),
    userAgent: `Melodious/${app.getVersion()} (${osLabel()})`,
    pickFirmwareFile: async (win) => {
      if (E2E && typeof globalThis.__melodiousWizardOverrides?.pickFirmwareFile === "function") {
        return globalThis.__melodiousWizardOverrides.pickFirmwareFile(win);
      }
      const options = {
        title: "Choose a Harmony Hub firmware bundle (.hfw2)",
        buttonLabel: "Choose",
        properties: ["openFile"],
        filters: [{ name: "Harmony Hub firmware (.hfw2)", extensions: ["hfw2"] }],
      };
      const parent = win && !win.isDestroyed?.() ? win : updateDialogParent();
      const picked = await (parent
        ? dialog.showOpenDialog(parent, options)
        : dialog.showOpenDialog(options));
      return picked.canceled ? null : picked.filePaths[0] || null;
    },
    pickHubZip: async (win) => {
      if (E2E && typeof globalThis.__melodiousWizardOverrides?.pickHubZip === "function") {
        return globalThis.__melodiousWizardOverrides.pickHubZip(win);
      }
      const options = {
        title: "Choose a Melodious hub zip",
        buttonLabel: "Choose",
        properties: ["openFile"],
        filters: [{ name: "Melodious hub zip (.zip)", extensions: ["zip"] }],
      };
      const parent = win && !win.isDestroyed?.() ? win : updateDialogParent();
      const picked = await (parent
        ? dialog.showOpenDialog(parent, options)
        : dialog.showOpenDialog(options));
      return picked.canceled ? null : picked.filePaths[0] || null;
    },
    detectAndClassifyImpl: (opts) =>
      E2E && typeof globalThis.__melodiousWizardOverrides?.detectAndClassify === "function"
        ? globalThis.__melodiousWizardOverrides.detectAndClassify(opts)
        : detectAndClassify(opts),
    runUsbProbeImpl: (opts) =>
      E2E && typeof globalThis.__melodiousWizardOverrides?.runUsbProbe === "function"
        ? globalThis.__melodiousWizardOverrides.runUsbProbe(opts)
        : runUsbProbe(opts),
    runWizardActionImpl: (opts) =>
      E2E && typeof globalThis.__melodiousWizardOverrides?.runWizardAction === "function"
        ? globalThis.__melodiousWizardOverrides.runWizardAction(opts)
        : runWizardAction(opts),
    installFreshHubImpl: (opts) =>
      E2E && typeof globalThis.__melodiousWizardOverrides?.installFreshHub === "function"
        ? globalThis.__melodiousWizardOverrides.installFreshHub(opts)
        : installFreshHub(opts),
  });
}

function createMainWindow() {
  mainWindow = new BrowserWindow({
    width: 1280,
    height: 840,
    minWidth: 360,
    minHeight: 560,
    backgroundColor: "#0e1014",
    title: "Melodious",
    webPreferences: {
      preload: path.join(__dirname, "preload.js"),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: true,
      webSecurity: true,
    },
  });

  attachWindowSecurity({
    win: mainWindow,
    openExternal: (url) =>
      E2E && typeof globalThis.__melodiousOpenExternal === "function"
        ? globalThis.__melodiousOpenExternal(url)
        : shell.openExternal(url),
  });

  mainWindow.on("closed", () => {
    mainWindow = null;
  });

  mainWindow.loadURL("melodious://app/");
  return mainWindow;
}

app.whenReady().then(() => {
  app.name = "Melodious";
  const storageBackend = E2E ? createE2eSafeStorage() : safeStorage;

  settingsStore = createSettingsStore({
    dir: app.getPath("userData"),
    safeStorage: storageBackend,
  });

  catalogService = createCatalogService({
    settingsStore,
    openSignInWindow: ({ client, clientId }) =>
      runSignInWindow({
        client,
        clientId,
        parentWindow: mainWindow,
      }),
    confirmAccountWrite: async ({ deviceName, protocols }) => {
      const { response } = await showMessage({
        type: "question",
        buttons: ["Continue", "Cancel"],
        defaultId: 0,
        cancelId: 1,
        message: "Add this device to your Logitech account for a moment?",
        detail:
          `To get this device's IR codes (${protocols.join(", ")}), Melodious will briefly add it to your ` +
          `Logitech account as "${deviceName}" and then remove it. Nothing else in your account changes.`,
      });
      return response === 0;
    },
  });

  // A relaunch after an update leaves the previous version next to the app.
  if (app.isPackaged) cleanupStages(bundlePathFromExec(process.execPath));
  updateStore = createUpdateStore({ dir: app.getPath("userData") });
  updateChecker = createUpdateChecker({
    store: updateStore,
    appVersion: app.getVersion(),
    arch: process.arch,
    platform: process.platform,
    getHubVersion: () => {
      const hub = settingsStore.getHub();
      return hub
        ? fetchHubVersion({ host: hub.host, port: hub.port, authHeader: settingsStore.getHubAuthHeader() })
        : Promise.resolve(null);
    },
  });

  if (process.env.MELODIOUS_INITIAL_HOST) {
    settingsStore.setHub({
      host: process.env.MELODIOUS_INITIAL_HOST,
      port: Number(process.env.MELODIOUS_INITIAL_PORT || 8080),
    });
  }

  pageMode = settingsStore.getHub() ? "shell" : "connect";

  // #563: the active hub's saved address stopped answering (Wi-Fi turned
  // off once Ethernet works, a new DHCP lease). Rediscover by Hub ID and
  // update the remembered address in place; the scheme reads the active
  // hub fresh per request, so the next request lands on the new address.
  // Single-flight with a cooldown: the unreachable path fires per poll.
  let rediscoveryInFlight = null;
  let lastRediscoveryAt = 0;
  const rediscoverActiveHub = () => {
    if (rediscoveryInFlight || process.env.MELODIOUS_E2E === "1") return rediscoveryInFlight;
    const now = Date.now();
    if (now - lastRediscoveryAt < 30_000) return null;
    const active = settingsStore.getActiveHub();
    if (!active?.hubId) return null;
    lastRediscoveryAt = now;
    rediscoveryInFlight = (async () => {
      try {
        const found = await discoverHubs({
          authHeaderFor: (candidate) => settingsStore.getHubAuthHeader(candidate),
        });
        const moved = await findMovedHub(active, found);
        if (!moved) return null;
        settingsStore.setHub({
          host: moved.host,
          port: moved.port,
          hubId: moved.hubId,
          id: active.id,
          activate: false,
        });
        lastUnreachableError = null;
        hubReachability = {
          ...hubReachability,
          [active.id]: { online: true, at: Date.now() },
        };
        if (mainWindow && !mainWindow.isDestroyed()) {
          mainWindow.webContents.send("desktop:hub-moved", {
            host: moved.host,
            port: moved.port,
            name: active.name,
          });
        }
        return moved;
      } catch {
        return null;
      } finally {
        rediscoveryInFlight = null;
      }
    })();
    return rediscoveryInFlight;
  };

  const shellDir = path.join(__dirname, "..", "build", "shell");
  const connectDir = path.join(__dirname, "connect");

  const schemeHandler = createSchemeHandler({
    shellDir,
    connectDir,
    getHub: () => settingsStore.getHub(),
    getSavedAuthHeader: (hub) => settingsStore.getHubAuthHeader(hub),
    getPageMode: () => pageMode,
    onHubAuthRequired: (info) => {
      if (mainWindow && !mainWindow.isDestroyed()) {
        mainWindow.webContents.send("desktop:hub-auth-required", info);
      }
    },
    onHubUnreachable: (info) => {
      rediscoverActiveHub();
      lastUnreachableError = "Can't reach the hub";
      const activeId = settingsStore.getActiveHubId();
      if (activeId) {
        hubReachability = {
          ...hubReachability,
          [activeId]: { online: false, at: Date.now() },
        };
      }
      if (mainWindow && !mainWindow.isDestroyed()) {
        mainWindow.webContents.send("desktop:hub-unreachable", info);
      }
    },
  });

  protocol.handle("melodious", (req) => schemeHandler.handle(req));

  attachSessionSecurity({
    ses: session.defaultSession,
    getMainWindow: () => mainWindow,
    showSaveDialog: (win, opts) =>
      E2E && typeof globalThis.__melodiousShowSaveDialog === "function"
        ? globalThis.__melodiousShowSaveDialog(win, opts)
        : dialog.showSaveDialogSync(win, opts),
  });

  registerIpcHandlers();
  Menu.setApplicationMenu(buildAppMenu());
  createMainWindow();
  startUpdateSchedule();

  app.on("activate", () => {
    if (BrowserWindow.getAllWindows().length === 0) {
      createMainWindow();
    }
  });
});

app.on("window-all-closed", () => {
  if (process.platform !== "darwin" || E2E) {
    app.quit();
  }
});
