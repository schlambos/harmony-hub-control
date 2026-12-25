import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import { createRequire } from "node:module";
import test from "node:test";

const require = createRequire(import.meta.url);
const {
  WIZARD_CHANNELS,
  createWizardIpcHandlers,
  runWizardAction,
  runWizardBridge,
} = require("../src/wizard/index.js");

async function runWizardRootIpc({ appVersion, action }) {
  const mainFrame = { url: "melodious://app/" };
  const mainWin = {
    isDestroyed: () => false,
    webContents: { mainFrame, send() {} },
  };
  const trustedEvent = { sender: mainWin.webContents, senderFrame: mainFrame };
  let capturedSpawnArgs = null;

  const fakeSpawn = (_cmd, args) => {
    capturedSpawnArgs = args;
    const child = new EventEmitter();
    child.stdin = { on() {}, write() {}, end() {} };
    child.stdout = new EventEmitter();
    child.stderr = new EventEmitter();
    child.kill = () => {};
    setImmediate(() => {
      child.stdout.emit(
        "data",
        Buffer.from(JSON.stringify({ type: "result", action, ok: true }) + "\n")
      );
      child.emit("close", 0);
    });
    return child;
  };

  const handlers = createWizardIpcHandlers({
    getMainWindow: () => mainWin,
    isWizardAvailable: () => true,
    appVersion,
    runWizardActionImpl: (opts) =>
      runWizardAction({
        ...opts,
        runBridgeImpl: (bridgeOpts) =>
          runWizardBridge({
            ...bridgeOpts,
            spawnImpl: fakeSpawn,
          }),
      }),
  });

  const result = await handlers[WIZARD_CHANNELS.runAction](trustedEvent, {
    action,
    confirmAction: action,
    host: "192.168.0.123",
  });

  return { result, args: capturedSpawnArgs };
}

test("wizard passes --dropbear-release v2.6.0 for app version 2.6.0", async () => {
  for (const action of ["lan-root-xmpp", "usb-root"]) {
    const { result, args } = await runWizardRootIpc({ appVersion: "2.6.0", action });
    assert.equal(result.ok, true);
    assert.ok(args.includes("--dropbear-release"), `${action} includes --dropbear-release`);
    assert.equal(args[args.indexOf("--dropbear-release") + 1], "v2.6.0");
    assert.equal(args.includes("desktop-v2.6.0"), false, `${action} must not ask for desktop-v2.6.0`);
  }
});

test("wizard passes --dropbear-release v2.6.0-rc5 for app version 2.6.0-rc5", async () => {
  for (const action of ["usb-root", "lan-root-xmpp"]) {
    const { result, args } = await runWizardRootIpc({ appVersion: "2.6.0-rc5", action });
    assert.equal(result.ok, true);
    assert.ok(args.includes("--dropbear-release"), `${action} includes --dropbear-release`);
    assert.equal(args[args.indexOf("--dropbear-release") + 1], "v2.6.0-rc5");
    assert.equal(args.includes("desktop-v2.6.0-rc5"), false, `${action} must not ask for desktop-v2.6.0-rc5`);
  }
});

test("wizard omits --dropbear-release when appVersion is empty or whitespace", async () => {
  for (const appVersion of ["", "   "]) {
    const { result, args } = await runWizardRootIpc({ appVersion, action: "lan-root-xmpp" });
    assert.equal(result.ok, true);
    assert.equal(args.includes("--dropbear-release"), false);
  }
});
