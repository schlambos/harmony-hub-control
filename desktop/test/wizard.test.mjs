import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import crypto from "node:crypto";
import { EventEmitter } from "node:events";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const { HUB_FILES, HUB_PLUGIN_PACKAGES, unzipCommand } = require("../src/hub-update.js");
const {
  WIZARD_CHANNELS,
  READONLY_BRIDGE_ACTIONS,
  MUTATING_BRIDGE_ACTIONS,
  hasBundledWizardResources,
  isWizardDevAvailable,
  VERDICTS,
  resolveHubRootDir,
  resolveBridgeScriptPath,
  resolveInstallerPaths,
  resolvePythonExecutable,
  buildIsolatedPythonEnv,
  validatePositiveRemoteId,
  validatePositiveHubId,
  buildBridgeArgs,
  buildInstallerArgs,
  detectHostKeyChanged,
  defaultSshKeygenPath,
  clearKnownHost,
  runWizardBridge,
  classifyHubSignals,
  detectAndClassify,
  runWizardAction,
  installFreshHub,
  createWizardIpcHandlers,
} = require("../src/wizard/index.js");
const wizardFlow = require("../src/wizard/flow.js");
const {
  isMachOHeader,
  isMachOFile,
  collectMachOFiles,
  signMachOFiles,
  REQUIRED_WIZARD_RESOURCES,
} = require("../scripts/after-pack.js");

test("wizard and Connect copy never assume a Mac", () => {
  for (const file of ["wizard/flow.js", "wizard/classifier.js", "connect/connect.js"]) {
    const text = fs.readFileSync(new URL(`../src/${file}`, import.meta.url), "utf8");
    assert.doesNotMatch(text, /\bMac\b|macOS Keychain/, file);
  }
});

test("wizard availability enables supported source platforms and complete Windows/macOS packages only", () => {
  const macRes = "/Applications/Melodious.app/Contents/Resources";
  const bundledSet = new Set([
    `${macRes}/wizard-python/bin/python3`,
    `${macRes}/hub-root/wizard_bridge.py`,
    `${macRes}/hub-root/dropbear_source.py`,
    `${macRes}/installer/install_webui.py`,
    `${macRes}/installer/dropbear_source.py`,
    `${macRes}/installer/payload/helpers/codex_flash_free`,
    `${macRes}/installer/payload/helpers/hal_multiremote_patch.json`,
    `${macRes}/installer/payload/helpers/hal_remotes_patch.json`,
  ]);

  assert.equal(isWizardDevAvailable({ isPackaged: false, platform: "darwin" }), true);
  assert.equal(
    isWizardDevAvailable({
      isPackaged: true,
      platform: "darwin",
      resourcesPath: macRes,
      existsSync: (p) => bundledSet.has(p),
    }),
    true
  );
  // Missing resourcesPath or any missing bundled file fails closed
  assert.equal(
    isWizardDevAvailable({ isPackaged: true, platform: "darwin", resourcesPath: "" }),
    false
  );
  assert.equal(
    isWizardDevAvailable({
      isPackaged: true,
      platform: "darwin",
      resourcesPath: macRes,
      existsSync: (p) => bundledSet.has(p) && !p.endsWith("dropbear_source.py"),
    }),
    false
  );
  assert.equal(
    hasBundledWizardResources({
      resourcesPath: macRes,
      platform: "darwin",
      existsSync: (p) => bundledSet.has(p),
    }),
    true
  );

  const winRes = "C:\\Users\\owner\\Melodious\\resources";
  const winSet = new Set([...bundledSet].map((p) =>
    p.replace(macRes, winRes).replace("wizard-python/bin/python3", "wizard-python/python.exe").replaceAll("/", "\\")
  ));
  assert.equal(isWizardDevAvailable({ isPackaged: false, platform: "win32" }), true);
  assert.equal(
    isWizardDevAvailable({
      isPackaged: true,
      platform: "win32",
      resourcesPath: winRes,
      existsSync: (p) => winSet.has(p),
    }),
    true
  );
  for (const required of winSet) {
    assert.equal(hasBundledWizardResources({ platform: "win32", resourcesPath: winRes,
      existsSync: (p) => winSet.has(p) && p !== required }), false, `missing ${required} fails closed`);
  }
  assert.equal(isWizardDevAvailable({ isPackaged: true, platform: "win32", resourcesPath: "" }), false);
  assert.equal(isWizardDevAvailable({ isPackaged: false, platform: "linux" }), true);
  assert.equal(isWizardDevAvailable({ isPackaged: false, platform: "freebsd" }), false);
  assert.equal(
    isWizardDevAvailable({
      isPackaged: true,
      platform: "linux",
      resourcesPath: macRes,
      existsSync: () => true,
    }),
    false
  );
});

test("defaultSshKeygenPath uses platform-native OpenSSH paths", () => {
  assert.equal(defaultSshKeygenPath("darwin", {}), "/usr/bin/ssh-keygen");
  assert.equal(defaultSshKeygenPath("linux", {}), "/usr/bin/ssh-keygen");
  assert.equal(defaultSshKeygenPath("win32", {}), "C:\\Windows\\System32\\OpenSSH\\ssh-keygen.exe");
  assert.equal(defaultSshKeygenPath("win32", { SystemRoot: "D:\\Windows" }), "D:\\Windows\\System32\\OpenSSH\\ssh-keygen.exe");
});

test("buildBridgeArgs enforces action allowlist, confirmAction guards, numeric remoteId, and forbids passwords on argv", () => {
  for (const okAction of READONLY_BRIDGE_ACTIONS) {
    const args = buildBridgeArgs({ action: okAction, host: "192.168.0.235", mask: true });
    assert.ok(args.includes(okAction));
    assert.ok(args.includes("--mask"));
    assert.ok(!args.includes("--confirm-action"));
  }

  for (const mutAction of MUTATING_BRIDGE_ACTIONS) {
    assert.throws(
      () => buildBridgeArgs({ action: mutAction }),
      /requires confirmAction/
    );
    if (mutAction === "post-root") {
      assert.throws(
        () => buildBridgeArgs({ action: "post-root", confirmAction: "post-root" }),
        /allowUnprovenPost=true/
      );
      const postArgs = buildBridgeArgs({
        action: "post-root",
        confirmAction: "post-root",
        allowUnprovenPost: true,
        host: "192.168.0.235",
      });
      assert.ok(postArgs.includes("--confirm-action"));
      assert.ok(postArgs.includes("--allow-unproven-post"));
    } else {
      const mutArgs = buildBridgeArgs({
        action: mutAction,
        confirmAction: mutAction,
        host: "192.168.0.235",
      });
      assert.ok(mutArgs.includes("--confirm-action"));
      assert.ok(mutArgs.includes(mutAction));
    }
  }

  for (const forbidden of [
    "factory-reset",
    "flash-firmware",
    "lan-root",
    "provision-wifi",
    "rm-rf",
  ]) {
    assert.throws(
      () => buildBridgeArgs({ action: forbidden }),
      /Disallowed wizard_bridge action/
    );
  }

  // Never allow Wi-Fi password on CLI argv
  assert.throws(
    () =>
      buildBridgeArgs({
        action: "usb-wifi-connect",
        confirmAction: "usb-wifi-connect",
        wifiPassword: "secret",
      }),
    /Wi-Fi password must never be passed on CLI argv/
  );
  assert.throws(
    () =>
      buildBridgeArgs({
        action: "usb-wifi-connect",
        confirmAction: "usb-wifi-connect",
        password: "secret",
      }),
    /Wi-Fi password must never be passed on CLI argv/
  );

  // Numeric remoteId validation
  assert.equal(validatePositiveRemoteId(20261111), 20261111);
  for (const badId of ["20261111", 0, -5, 3.14, NaN, null, undefined, true]) {
    assert.throws(() => validatePositiveRemoteId(badId), /strictly positive integer/);
    if (badId !== null && badId !== undefined && badId !== "") {
      assert.throws(
        () =>
          buildBridgeArgs({
            action: "usb-provision-local",
            confirmAction: "usb-provision-local",
            remoteId: badId,
          }),
        /strictly positive integer/
      );
    }
  }

  assert.throws(() => buildBridgeArgs({ usbBackend: "libusb-raw" }), /Invalid USB backend/);
  assert.throws(() => buildBridgeArgs({ timeoutMs: 0 }), /Invalid timeoutMs/);
  assert.throws(() => buildBridgeArgs({ host: "--option-inject" }), /Invalid hub host/);
  assert.throws(() => buildBridgeArgs({ host: "192.168.0.1\n" }), /Invalid hub host/);
  assert.throws(() => buildBridgeArgs({ usbDevicePath: "-bad" }), /Invalid USB device path/);
  assert.throws(
    () =>
      buildBridgeArgs({
        action: "usb-flash-firmware",
        confirmAction: "usb-flash-firmware",
        firmwareFile: "/tmp/not-a-bundle.zip",
      }),
    /must end with \.hfw2/
  );
});

test("resolvePythonExecutable, bridge/installer packaged resource resolvers, and isolated Python env work across packaged & source modes", () => {
  const macRes = "/Applications/Melodious.app/Contents/Resources";

  // 1. MELODIOUS_WIZARD_PYTHON always overrides both packaged and .venv Python
  assert.equal(
    resolvePythonExecutable({
      env: { MELODIOUS_WIZARD_PYTHON: "/custom/python3" },
      isPackaged: true,
      resourcesPath: macRes,
      existsSync: () => true,
    }),
    "/custom/python3"
  );

  // 2. Packaged macOS resolves Contents/Resources/wizard-python/bin/python3
  assert.equal(
    resolvePythonExecutable({
      env: {},
      platform: "darwin",
      isPackaged: true,
      resourcesPath: macRes,
      existsSync: (p) => p === `${macRes}/wizard-python/bin/python3`,
    }),
    `${macRes}/wizard-python/bin/python3`
  );

  // 3. Source checkout ignores resourcesPath when isPackaged=false and prefers .venv
  const winRes = "C:\\Melodious\\resources";
  assert.equal(resolvePythonExecutable({ env: {}, platform: "win32", isPackaged: true,
    resourcesPath: winRes, existsSync: (p) => p === `${winRes}\\wizard-python\\python.exe` }),
  `${winRes}\\wizard-python\\python.exe`);
  assert.equal(resolveBridgeScriptPath({ platform: "win32", isPackaged: true, resourcesPath: winRes }),
    `${winRes}\\hub-root\\wizard_bridge.py`);
  assert.deepEqual(resolveInstallerPaths({ platform: "win32", isPackaged: true, resourcesPath: winRes }), {
    installerScriptPath: `${winRes}\\installer\\install_webui.py`,
    helpersDirPath: `${winRes}\\installer\\payload\\helpers`,
    dropbearSourcePath: `${winRes}\\installer\\dropbear_source.py`,
  });
  assert.equal(
    resolvePythonExecutable({
      env: {},
      platform: "darwin",
      isPackaged: false,
      resourcesPath: macRes,
      hubRootDir: "/repo/tools/hub-root",
      existsSync: (p) =>
        p === `${macRes}/wizard-python/bin/python3` ||
        p === "/repo/tools/hub-root/.venv/bin/python",
    }),
    "/repo/tools/hub-root/.venv/bin/python"
  );
  assert.equal(
    resolvePythonExecutable({
      env: {},
      platform: "win32",
      isPackaged: false,
      hubRootDir: "C:\\repo\\tools\\hub-root",
      existsSync: (p) => p === "C:\\repo\\tools\\hub-root\\.venv\\Scripts\\python.exe",
    }),
    "C:\\repo\\tools\\hub-root\\.venv\\Scripts\\python.exe"
  );
  assert.equal(
    resolvePythonExecutable({
      env: {},
      platform: "darwin",
      isPackaged: false,
      hubRootDir: "/repo/tools/hub-root",
      existsSync: () => false,
    }),
    "python3"
  );

  // 4. Bridge & installer paths resolve from resourcesPath when packaged and repoRoot in source mode
  assert.equal(
    resolveHubRootDir({
      isPackaged: true,
      platform: "darwin",
      resourcesPath: macRes,
      repoRoot: "/repo",
    }),
    `${macRes}/hub-root`
  );
  assert.equal(
    resolveBridgeScriptPath({
      isPackaged: true,
      platform: "darwin",
      resourcesPath: macRes,
      repoRoot: "/repo",
    }),
    `${macRes}/hub-root/wizard_bridge.py`
  );
  assert.equal(
    resolveBridgeScriptPath({
      isPackaged: false,
      platform: "darwin",
      resourcesPath: macRes,
      repoRoot: "/repo",
    }),
    "/repo/tools/hub-root/wizard_bridge.py"
  );

  assert.deepEqual(
    resolveInstallerPaths({
      isPackaged: true,
      platform: "darwin",
      resourcesPath: macRes,
      repoRoot: "/repo",
    }),
    {
      installerScriptPath: `${macRes}/installer/install_webui.py`,
      helpersDirPath: `${macRes}/installer/payload/helpers`,
      dropbearSourcePath: `${macRes}/installer/dropbear_source.py`,
    }
  );
  assert.deepEqual(
    resolveInstallerPaths({
      isPackaged: false,
      platform: "darwin",
      resourcesPath: macRes,
      repoRoot: "/repo",
    }),
    {
      installerScriptPath: "/repo/install_webui.py",
      helpersDirPath: "/repo/payload/helpers",
      dropbearSourcePath: "/repo/dropbear_source.py",
    }
  );

  // 5. Isolated Python env scrubs host Python variables and prevents .pyc writes in Resources
  const isolated = buildIsolatedPythonEnv(
    {
      PATH: "/usr/bin:/bin",
      PYTHONHOME: "/opt/homebrew/Cellar/python",
      PYTHONPATH: "/Users/test/custom-site",
      PYTHONUSERBASE: "/Users/test/.local",
      VIRTUAL_ENV: "/Users/test/.venv",
      __PYVENV_LAUNCHER__: "/Library/Frameworks/Python.framework/Versions/3.12/bin/python3",
    },
    { HARMONY_NO_PAUSE: "1" }
  );
  assert.equal(isolated.PATH, "/usr/bin:/bin");
  assert.equal(isolated.PYTHONHOME, undefined);
  assert.equal(isolated.PYTHONPATH, undefined);
  assert.equal(isolated.PYTHONUSERBASE, undefined);
  assert.equal(isolated.VIRTUAL_ENV, undefined);
  assert.equal(isolated.__PYVENV_LAUNCHER__, undefined);
  assert.equal(isolated.PYTHONNOUSERSITE, "1");
  assert.equal(isolated.PYTHONDONTWRITEBYTECODE, "1");
  assert.equal(isolated.PYTHONUNBUFFERED, "1");
  assert.equal(isolated.HARMONY_NO_PAUSE, "1");
  const windowsEnv = buildIsolatedPythonEnv({ SystemRoot: "C:\\Windows", Path: "C:\\Windows\\System32\\OpenSSH", PYTHONPATH: "bad" });
  assert.equal(windowsEnv.SystemRoot, "C:\\Windows");
  assert.equal(windowsEnv.Path, "C:\\Windows\\System32\\OpenSSH");
  assert.equal(windowsEnv.PYTHONPATH, undefined);
});

test("packaging never bundles Dropbear, and rooting fetches the app's release", () => {
  const yml = fs.readFileSync(
    path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../electron-builder.yml"), "utf8");
  assert.equal((yml.match(/- "!dropbearmulti"/g) || []).length, 2, "both hub-root extraResources exclude it");
  assert.equal((yml.match(/to: hub-root\/dropbear_source\.py/g) || []).length, 2, "the fetcher ships beside the root tool");
  assert.ok(!REQUIRED_WIZARD_RESOURCES.some((parts) => parts.includes("dropbearmulti")));
  const args = buildBridgeArgs({
    action: "lan-root-xmpp",
    confirmAction: "lan-root-xmpp",
    host: "192.168.0.123",
    dropbearRelease: "desktop-v2.6.0",
  });
  assert.ok(args.includes("--dropbear-release"));
  assert.equal(args[args.indexOf("--dropbear-release") + 1], "desktop-v2.6.0");
});

test("after-pack.js detects Mach-O binaries/dylibs/.so and skips ELF MIPS binaries (dropbearmulti, codex_flash_free), scripts, and symlinks", () => {
  // Thin 64-bit LE (arm64 / x86_64) & BE, thin 32-bit LE & BE, fat Mach-O
  assert.equal(isMachOHeader(Buffer.from([0xcf, 0xfa, 0xed, 0xfe, 0, 0, 0, 0])), true);
  assert.equal(isMachOHeader(Buffer.from([0xfe, 0xed, 0xfa, 0xcf, 0, 0, 0, 0])), true);
  assert.equal(isMachOHeader(Buffer.from([0xce, 0xfa, 0xed, 0xfe, 0, 0, 0, 0])), true);
  assert.equal(isMachOHeader(Buffer.from([0xfe, 0xed, 0xfa, 0xce, 0, 0, 0, 0])), true);
  assert.equal(isMachOHeader(Buffer.from([0xca, 0xfe, 0xba, 0xbe, 0, 0, 0, 2])), true);

  // ELF (\x7fELF), Java .class (0xcafebabe major=52), shebang, JSON, short buffer
  assert.equal(isMachOHeader(Buffer.from([0x7f, 0x45, 0x4c, 0x46, 1, 2, 1, 0])), false);
  assert.equal(isMachOHeader(Buffer.from([0xca, 0xfe, 0xba, 0xbe, 0, 0, 0, 52])), false);
  assert.equal(isMachOHeader(Buffer.from("#!/usr/bin/env python3\n", "utf8")), false);
  assert.equal(isMachOHeader(Buffer.from('{"ok":true}\n', "utf8")), false);
  assert.equal(isMachOHeader(Buffer.from([0xcf, 0xfa])), false);

  const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
  const realDropbear = path.join(repoRoot, "tools", "hub-root", "dropbearmulti");
  const realFlashFree = path.join(repoRoot, "payload", "helpers", "codex_flash_free");
  assert.equal(isMachOFile(realDropbear), false, "MIPS ELF dropbearmulti must not be detected as Mach-O");
  assert.equal(isMachOFile(realFlashFree), false, "MIPS ELF codex_flash_free must not be detected as Mach-O");

  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-afterpack-test-"));
  try {
    const pyBinDir = path.join(tmpDir, "wizard-python", "bin");
    const pyLibDir = path.join(tmpDir, "wizard-python", "lib");
    const siteDir = path.join(pyLibDir, "python3.12", "site-packages");
    const hubRootDir = path.join(tmpDir, "hub-root");
    const helpersDir = path.join(tmpDir, "installer", "payload", "helpers");
    fs.mkdirSync(pyBinDir, { recursive: true });
    fs.mkdirSync(siteDir, { recursive: true });
    fs.mkdirSync(hubRootDir, { recursive: true });
    fs.mkdirSync(helpersDir, { recursive: true });

    const fakeMachO64 = Buffer.alloc(32);
    fakeMachO64.writeUInt32LE(0xfeedfacf, 0);

    const pyExe = path.join(pyBinDir, "python3.12");
    const libPy = path.join(pyLibDir, "libpython3.12.dylib");
    const hidSo = path.join(siteDir, "hid.cpython-312-darwin.so");
    fs.writeFileSync(pyExe, fakeMachO64);
    fs.writeFileSync(libPy, fakeMachO64);
    fs.writeFileSync(hidSo, fakeMachO64);

    if (process.platform !== "win32") {
      fs.symlinkSync("python3.12", path.join(pyBinDir, "python3"));
    }

    // Copy real MIPS ELF binaries + Python/JSON files into the resource tree
    fs.copyFileSync(realDropbear, path.join(hubRootDir, "dropbearmulti"));
    fs.writeFileSync(path.join(hubRootDir, "wizard_bridge.py"), "#!/usr/bin/env python3\n");
    fs.copyFileSync(realFlashFree, path.join(helpersDir, "codex_flash_free"));
    fs.writeFileSync(path.join(helpersDir, "hal_remotes_patch.json"), "{}\n");

    const collected = collectMachOFiles([
      path.join(tmpDir, "wizard-python"),
      hubRootDir,
      path.join(tmpDir, "installer"),
    ]);
    assert.deepEqual(collected, [libPy, hidSo, pyExe], "libraries/extensions signed before executable; ELF/symlinks/scripts skipped");

    const signedCalls = [];
    signMachOFiles([tmpDir], {
      execFileSyncImpl: (cmd, args) => {
        signedCalls.push([cmd, args]);
      },
    });
    assert.deepEqual(signedCalls, [
      ["codesign", ["--force", "--sign", "-", libPy]],
      ["codesign", ["--force", "--sign", "-", hidSo]],
      ["codesign", ["--force", "--sign", "-", pyExe]],
    ]);
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

test("runWizardBridge parses fragmented NDJSON chunks, pipes stdinJson without leaking secrets to argv, and spawns real wizard_bridge.py", async () => {
  const seen = [];
  let capturedSpawnArgs = null;
  let capturedStdio = null;
  let capturedStdinText = "";

  const fakeSpawn = (_cmd, args, opts) => {
    capturedSpawnArgs = args;
    capturedStdio = opts.stdio;
    const child = new EventEmitter();
    child.stdin = {
      on() {},
      write(chunk) {
        capturedStdinText += String(chunk);
      },
      end() {},
    };
    child.stdout = new EventEmitter();
    child.stderr = new EventEmitter();
    child.kill = () => {};
    setImmediate(() => {
      child.stdout.emit("data", Buffer.from('{"type":"step","step":"usb-wifi-con'));
      child.stdout.emit(
        "data",
        Buffer.from(
          'nect","message":"Writing Wi-Fi credentials (TopSecretPass99)"}\n{"type":"result","action":"usb-wifi-connect","ok":true,"wifiConnect":{"ok":true}}\n'
        )
      );
      child.emit("close", 0);
    });
    return child;
  };

  const out = await runWizardBridge({
    action: "usb-wifi-connect",
    confirmAction: "usb-wifi-connect",
    stdinJson: { ssid: "MyHomeWiFi", password: "TopSecretPass99" },
    spawnImpl: fakeSpawn,
    onEvent: (e) => seen.push(e),
  });
  assert.equal(out.ok, true);
  assert.deepEqual(capturedStdio, ["pipe", "pipe", "pipe"]);
  assert.deepEqual(capturedSpawnArgs.slice(0, 2), ["-u", "-B"]);
  assert.equal(capturedSpawnArgs.join(" ").includes("TopSecretPass99"), false);
  assert.equal(JSON.parse(capturedStdinText.trim()).password, "TopSecretPass99");
  // Secret is scrubbed even if echoed in stdout
  assert.equal(JSON.stringify(seen).includes("TopSecretPass99"), false);
  assert.match(seen[0].message, /<redacted>/);

  // Spawn the real tools/hub-root/wizard_bridge.py with --skip-usb (pure offline run)
  const realOut = await runWizardBridge({
    action: "classify",
    skipUsb: true,
    mask: true,
  });
  assert.equal(realOut.exitCode, 1);
  assert.equal(realOut.result?.type, "result");
  assert.equal(realOut.result?.classification?.verdict, "unknown");
});

test("runWizardBridge idle timeout is reset by stdout progress (never kills a steadily-progressing step) but fires on a true stall", async () => {
  const makeChild = (schedule) => {
    const child = new EventEmitter();
    child.stdin = { on() {}, write() {}, end() {} };
    child.stdout = new EventEmitter();
    child.stderr = new EventEmitter();
    child.killed = false;
    child.kill = () => {
      child.killed = true;
      child.emit("close", null);
    };
    schedule(child);
    return child;
  };

  // A) Steady heartbeats every 20ms keep the 60ms idle window from ever firing,
  //    even though the whole run (~200ms) far exceeds that window. This is the
  //    regression guard: the old absolute timer SIGKILLed a healthy upload.
  const progressing = await runWizardBridge({
    action: "usb-root",
    confirmAction: "usb-root",
    host: "192.168.0.5",
    processTimeoutMs: 5000,
    idleTimeoutMs: 60,
    spawnImpl: () =>
      makeChild((child) => {
        let n = 0;
        const t = setInterval(() => {
          n += 1;
          child.stdout.emit(
            "data",
            Buffer.from(`{"type":"progress","step":"usb-root","phase":"upload-chunks","index":${n},"total":10}\n`)
          );
          if (n >= 10) {
            clearInterval(t);
            child.stdout.emit(
              "data",
              Buffer.from('{"type":"result","action":"usb-root","ok":true,"root":{"ok":true}}\n')
            );
            child.emit("close", 0);
          }
        }, 20);
      }),
  });
  assert.equal(progressing.timedOut, false);
  assert.equal(progressing.ok, true);
  assert.equal(progressing.killedByIdle, undefined);

  // B) One event, then silence: the idle timer fires and reports "no progress"
  //    (honest), not a cable fault.
  const stalled = await runWizardBridge({
    action: "usb-root",
    confirmAction: "usb-root",
    host: "192.168.0.5",
    processTimeoutMs: 5000,
    idleTimeoutMs: 60,
    spawnImpl: () =>
      makeChild((child) => {
        setImmediate(() =>
          child.stdout.emit("data", Buffer.from('{"type":"step","step":"usb-root"}\n'))
        );
      }),
  });
  assert.equal(stalled.timedOut, true);
  assert.equal(stalled.timedOutReason, "idle");
  assert.match(stalled.error, /no progress/i);
});

test("classifyHubSignals covers all five verdicts, offline USB getProvisionInfo classification, warn-on-mismatch, firmware gate, USB wedge, and masking", () => {
  // 1. Fresh hub + user picked "provisioned" -> mismatch warning
  const freshWithWrongIntent = classifyHubSignals({
    userIntent: "provisioned",
    ssdpCandidates: [{ host: "192.168.0.235", location: "http://192.168.0.235:8088/description.xml", usn: "uuid:1234" }],
    webUiProbe: null,
    bridgeResult: {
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
      lan: {
        ok: true,
        host: "<ip-redacted>",
        provisionInfo: { ok: true, provisioned: false, mode: null, keys: ["discoveryServer", "se"] },
        ports: { 8080: false, 8088: true, 5222: false, 22: false },
      },
    },
    mask: true,
  });
  assert.equal(freshWithWrongIntent.verdict, VERDICTS.FRESH);
  assert.equal(freshWithWrongIntent.mismatch.hasMismatch, true);
  assert.equal(freshWithWrongIntent.mismatch.recommendedIntent, "fresh");
  assert.equal(freshWithWrongIntent.firmwareGate.passes, true);
  assert.equal(JSON.stringify(freshWithWrongIntent).includes("192.168.0.235"), false);

  // 2. Wi-Fi-less hub over USB ONLY that is still provisioned to an account (preflight hasHubId=false, USB getProvisionInfo provisioned=true)
  const usbOnlyProvisioned = classifyHubSignals({
    userIntent: "fresh",
    ssdpCandidates: [],
    webUiProbe: null,
    bridgeResult: {
      usb: {
        ok: true,
        connected: true,
        deviceCount: 1,
        device: { backend: "hidapi", vendorId: "046D", productId: "C129" },
        preflight: { ok: true, hasHubId: false, pairedDeviceCount: 1 },
        sysinfo: { ok: true, fwVer: "4.15.600", skinDecimal: 106, ramSize: "64MB" },
        provisionInfo: {
          ok: true,
          provisioned: true,
          mode: 3,
          hasActiveRemoteId: true,
          remoteIdType: "number",
          hasAccountId: true,
          isLocalAccountHint: false,
        },
        discoveryInfo: {
          ok: true,
          provisioned: true,
          mode: 3,
          hasRemoteId: true,
          currentFwVersion: "4.15.600",
        },
        usbWedge: false,
      },
      lan: { ok: false, skipped: true },
    },
    mask: true,
  });
  assert.equal(usbOnlyProvisioned.verdict, VERDICTS.PROVISIONED_LOCAL);
  assert.equal(usbOnlyProvisioned.signals.usb.provisioned, true);
  assert.equal(usbOnlyProvisioned.mismatch.hasMismatch, true);
  assert.equal(usbOnlyProvisioned.mismatch.recommendedIntent, "provisioned");

  // 3. Provisioned XMPP-on hub + user picked "fresh" -> destructive-reset mismatch warning + firmware gate fail
  const xmppOnWithFreshIntent = classifyHubSignals({
    userIntent: "fresh",
    bridgeResult: {
      usb: {
        ok: true,
        connected: true,
        deviceCount: 1,
        preflight: { ok: true, hasHubId: true },
        sysinfo: { ok: true, fwVer: "4.15.330", skinDecimal: 106, ramSize: "32MB" },
        usbWedge: false,
      },
      lan: {
        ok: true,
        host: "<ip-redacted>",
        provisionInfo: { ok: true, provisioned: true, mode: 3, hasActiveRemoteId: true, remoteIdType: "number" },
        ports: { 8080: false, 8088: true, 5222: true, 22: false },
      },
    },
    mask: true,
  });
  assert.equal(xmppOnWithFreshIntent.verdict, VERDICTS.PROVISIONED_XMPP_ON);
  assert.equal(xmppOnWithFreshIntent.mismatch.hasMismatch, true);
  assert.equal(xmppOnWithFreshIntent.mismatch.recommendedIntent, "provisioned");
  assert.equal(xmppOnWithFreshIntent.firmwareGate.passes, false);

  // 4. Provisioned local hub over USB with string remoteId trap
  const localStringTrap = classifyHubSignals({
    userIntent: "provisioned",
    bridgeResult: {
      usb: {
        ok: true,
        connected: true,
        preflight: { ok: true, hasHubId: false },
        provisionInfo: {
          ok: true,
          provisioned: true,
          mode: 3,
          hasActiveRemoteId: true,
          remoteIdType: "string",
          isLocalAccountHint: true,
        },
        usbWedge: true,
        error: "LTCP hbus error frame",
      },
      lan: { ok: false, skipped: true },
    },
    mask: true,
  });
  assert.equal(localStringTrap.verdict, VERDICTS.PROVISIONED_LOCAL);
  assert.equal(localStringTrap.mismatch.hasMismatch, true);
  assert.match(localStringTrap.mismatch.title, /JSON string/);
  assert.equal(localStringTrap.usbWedge.wedged, true);

  // 5. Melodious already installed (:8080 responds)
  const melodiousInstalled = classifyHubSignals({
    userIntent: "fresh",
    webUiProbe: { host: "192.168.0.100", port: 8080, firmware: "4.15.600", authRequired: false },
    bridgeResult: {
      usb: { ok: false, connected: false },
      lan: {
        ok: true,
        ports: { 8080: true, 8088: true, 5222: false, 22: true },
      },
    },
    mask: true,
  });
  assert.equal(melodiousInstalled.verdict, VERDICTS.MELODIOUS_INSTALLED);
  assert.equal(melodiousInstalled.mismatch.hasMismatch, true);
  assert.equal(melodiousInstalled.firmwareGate.passes, true);
  // #421: point at the desktop app's own menu (Melodious on macOS, File on
  // Windows/Linux), never the hub web app's Settings → Updates.
  assert.match(melodiousInstalled.mismatch.message, /Reinstall \/ Repair Hub Software… from the (Melodious|File) menu/);
  assert.match(melodiousInstalled.recommendedNextStep, /Reinstall \/ Repair Hub Software… from the (Melodious|File) menu/);
});

test("detectAndClassify, runWizardAction, and wizard:* IPC handlers enforce sender security, isWizardDevAvailable gating, stdin piping, and native .hfw2 dialog", async () => {
  const sentEvents = [];
  const mainFrame = { url: "melodious://app/" };
  const mainWin = {
    isDestroyed: () => false,
    webContents: {
      mainFrame,
      send(channel, payload) {
        sentEvents.push([channel, payload]);
      },
    },
  };
  const trustedEvent = { sender: mainWin.webContents, senderFrame: mainFrame };
  const untrustedEvent = { sender: {}, senderFrame: mainFrame };

  // 1. Test isWizardDevAvailable gating on IPC handlers (non-macOS or missing resources disabled)
  const disabledHandlers = createWizardIpcHandlers({
    getMainWindow: () => mainWin,
    isWizardAvailable: () => isWizardDevAvailable({ isPackaged: true, platform: "win32" }),
  });
  await assert.rejects(
    () => disabledHandlers[WIZARD_CHANNELS.detectClassify](trustedEvent, {}),
    /Root Wizard dev actions are not available/
  );
  await assert.rejects(
    () =>
      disabledHandlers[WIZARD_CHANNELS.runAction](trustedEvent, {
        action: "usb-wifi-scan",
      }),
    /Root Wizard dev actions are not available/
  );

  // 2. Test active IPC handlers
  let capturedBridgeHost = null;
  let lastActionBridgeOpts = null;
  let dialogPickedPath = "/Users/owner/Downloads/4.15.600.2987731.hfw2";

  const handlers = createWizardIpcHandlers({
    getMainWindow: () => mainWin,
    isWizardAvailable: () => isWizardDevAvailable({ isPackaged: false, platform: "darwin" }),
    pickFirmwareFile: async () => dialogPickedPath,
    detectAndClassifyImpl: (opts) =>
      detectAndClassify({
        ...opts,
        scanSsdpImpl: async () => [{ host: "192.168.0.235", webUiPort: 8080, hbusPort: 8088 }],
        probeHubImpl: async () => null,
        runBridgeImpl: async (bOpts) => {
          capturedBridgeHost = bOpts.host;
          bOpts.onEvent?.({ type: "step", step: "usb-preflight", message: "Reading /rf/deviceinfo" });
          return {
            ok: true,
            exitCode: 0,
            pythonPath: "python3",
            events: [],
            result: {
              type: "result",
              ok: true,
              usb: {
                ok: true,
                connected: true,
                deviceCount: 1,
                preflight: { ok: true, hasHubId: false },
                sysinfo: { ok: true, fwVer: "4.15.600" },
                provisionInfo: { ok: true, provisioned: false },
              },
              lan: {
                ok: true,
                host: "<ip-redacted>",
                provisionInfo: { ok: true, provisioned: false },
                ports: { 8080: false, 8088: true, 5222: false, 22: false },
              },
            },
          };
        },
      }),
    runWizardActionImpl: (opts) =>
      runWizardAction({
        ...opts,
        runBridgeImpl: async (bOpts) => {
          lastActionBridgeOpts = bOpts;
          return {
            ok: true,
            exitCode: 0,
            pythonPath: "python3",
            events: [],
            result: { type: "result", action: bOpts.action, ok: true },
          };
        },
      }),
  });

  await assert.rejects(
    () => handlers[WIZARD_CHANNELS.detectClassify](untrustedEvent, {}),
    /Untrusted IPC sender/
  );
  await assert.rejects(
    () => handlers[WIZARD_CHANNELS.runAction](untrustedEvent, { action: "usb-wifi-scan" }),
    /Untrusted IPC sender/
  );

  const res = await handlers[WIZARD_CHANNELS.detectClassify](trustedEvent, {
    userIntent: "fresh",
    host: "",
    mask: true,
  });
  // USB connected with no unmasked discoveryInfo.ip: must NOT merge another hub's SSDP host
  assert.equal(capturedBridgeHost, "");
  assert.equal(res.verdict, "fresh");
  assert.equal(res.mismatch.hasMismatch, false);
  assert.ok(sentEvents.some(([ch, evt]) => ch === WIZARD_CHANNELS.event && evt.step === "usb-preflight"));

  // 3. Renderer-supplied firmwareFile path is rejected; native dialog path is used instead
  await assert.rejects(
    () =>
      handlers[WIZARD_CHANNELS.runAction](trustedEvent, {
        action: "usb-flash-firmware",
        confirmAction: "usb-flash-firmware",
        firmwareFile: "/etc/passwd",
      }),
    /Renderer-supplied firmwareFile path is not permitted/
  );

  const flashRes = await handlers[WIZARD_CHANNELS.runAction](trustedEvent, {
    action: "usb-flash-firmware",
    confirmAction: "usb-flash-firmware",
  });
  assert.equal(flashRes.ok, true);
  assert.equal(lastActionBridgeOpts.firmwareFile, "/Users/owner/Downloads/4.15.600.2987731.hfw2");

  // Canceled native dialog returns canceled=true without running bridge
  dialogPickedPath = null;
  const canceledRes = await handlers[WIZARD_CHANNELS.runAction](trustedEvent, {
    action: "usb-flash-firmware",
    confirmAction: "usb-flash-firmware",
  });
  assert.equal(canceledRes.ok, false);
  assert.equal(canceledRes.canceled, true);

  // 4. Wi-Fi connect validates SSID and passes password via stdinJson
  await assert.rejects(
    () =>
      handlers[WIZARD_CHANNELS.runAction](trustedEvent, {
        action: "usb-wifi-connect",
        confirmAction: "usb-wifi-connect",
        ssid: "",
        password: "secret",
      }),
    /Invalid Wi-Fi SSID/
  );
  await handlers[WIZARD_CHANNELS.runAction](trustedEvent, {
    action: "usb-wifi-connect",
    confirmAction: "usb-wifi-connect",
    ssid: "HomeWiFi",
    password: "MySecretPassword",
  });
  assert.deepEqual(lastActionBridgeOpts.stdinJson, {
    ssid: "HomeWiFi",
    password: "MySecretPassword",
    encryption: "WPA2-PSK",
    noSave: false,
  });

  // 5. Provision local rejects string remoteId and accepts positive integer
  await assert.rejects(
    () =>
      handlers[WIZARD_CHANNELS.runAction](trustedEvent, {
        action: "usb-provision-local",
        confirmAction: "usb-provision-local",
        remoteId: "20261111",
      }),
    /strictly positive integer/
  );
  await handlers[WIZARD_CHANNELS.runAction](trustedEvent, {
    action: "usb-provision-local",
    confirmAction: "usb-provision-local",
    remoteId: 20261111,
  });
  assert.equal(lastActionBridgeOpts.remoteId, 20261111);
  assert.equal(lastActionBridgeOpts.stdinJson.remoteId, 20261111);
});

function makeSyntheticVerifiedPayload(version = "2.1.0") {
  const md5 = (buf) => crypto.createHash("md5").update(buf).digest("hex");
  return {
    version,
    files: Object.entries(HUB_FILES).map(([rel, [dest, mode, reboot]]) => {
      const body = Buffer.from(`${rel} ${version}\n`, "utf8");
      return {
        rel,
        dest,
        mode,
        reboot,
        body,
        md5: md5(body),
        name: rel.replace(/\//g, "_"),
      };
    }),
  };
}

test("installFreshHub stages verified payload + install_webui.py, enforces CLI flags and verdict=ALLOWED, probes :8080, and always cleans up temp dirs", async () => {
  for (const badHubId of ["20264150", 0, -9, 1.5, NaN, null, undefined, false]) {
    assert.throws(() => validatePositiveHubId(badHubId), /strictly positive integer/);
  }
  const defaultArgs = buildInstallerArgs({
    installerPath: "/tmp/stage/install_webui.py",
    host: "192.168.0.235",
    hubId: 20264150,
  });
  assert.deepEqual(defaultArgs, [
    "/tmp/stage/install_webui.py",
    "--hub-host",
    "192.168.0.235",
    "--hub-id",
    "20264150",
    "--no-prompt",
    "--mqtt-disabled",
    "--remove-root-tool-leftovers",
  ]);
  const preflightNoCleanupArgs = buildInstallerArgs({
    installerPath: "/tmp/stage/install_webui.py",
    host: "192.168.0.235",
    hubId: 20264150,
    keyPath: "/Users/owner/.ssh/harmony_owner_ed25519",
    sshPort: 2222,
    removeRootToolLeftovers: false,
    preflightOnly: true,
  });
  assert.ok(!preflightNoCleanupArgs.includes("--remove-root-tool-leftovers"));
  assert.ok(preflightNoCleanupArgs.includes("--preflight-only"));
  assert.ok(preflightNoCleanupArgs.includes("--port"));
  assert.ok(preflightNoCleanupArgs.includes("2222"));

  const tmpRootDir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-wiz-inst-test-"));
  const fakeKeyPath = path.join(os.tmpdir(), `melodious-wiz-key-${process.pid}`);
  fs.writeFileSync(fakeKeyPath, "fake-private-key", { mode: 0o600 });
  const server = http.createServer();
  try {
    const fakeZipBytes = Buffer.from("PK-synthetic-hub-zip", "utf8");
    const fakeZipSha = crypto.createHash("sha256").update(fakeZipBytes).digest("hex");
    const sumsBody = `${fakeZipSha}  melodious-hub-2.1.0.zip\n`;

    server.on("request", (req, res) => {
      if (req.url === "/repos/schlambos/harmony-hub-control/releases") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(
          JSON.stringify([
            {
              tag_name: "v2.1.0",
              draft: false,
              prerelease: false,
              published_at: "2026-11-15T00:00:00Z",
              html_url: "https://github.com/schlambos/harmony-hub-control/releases/tag/v2.1.0",
              assets: [
                {
                  name: "melodious-hub-2.1.0.zip",
                  browser_download_url: `http://127.0.0.1:${server.address().port}/assets/melodious-hub-2.1.0.zip`,
                },
                {
                  name: "SHA256SUMS.txt",
                  browser_download_url: `http://127.0.0.1:${server.address().port}/assets/SHA256SUMS.txt`,
                },
              ],
            },
          ])
        );
        return;
      }
      if (req.url === "/assets/SHA256SUMS.txt") {
        res.writeHead(200, { "Content-Type": "text/plain" });
        res.end(sumsBody);
        return;
      }
      if (req.url === "/assets/melodious-hub-2.1.0.zip") {
        res.writeHead(200, { "Content-Length": String(fakeZipBytes.length) });
        res.end(fakeZipBytes);
        return;
      }
      res.writeHead(404);
      res.end();
    });
    await new Promise((r) => server.listen(0, "127.0.0.1", r));
    const baseUrl = `http://127.0.0.1:${server.address().port}`;

    // 1. Successful "latest" install: stages payload + helpers + install_webui.py, streams events, verifies ALLOWED + :8080, cleans up temp dir
    let inspectedWorkspace = null;
    let capturedArgs = null;
    const events = [];
    let probeCalls = 0;

    const latestRes = await installFreshHub({
      source: "latest",
      host: "192.168.0.235",
      hubId: 20264150,
      keyPath: fakeKeyPath,
      releasesUrl: `${baseUrl}/repos/schlambos/harmony-hub-control/releases`,
      allowUrl: (u) => u.startsWith(baseUrl) || u.startsWith("https://github.com/schlambos/harmony-hub-control/"),
      readLocalHubZipImpl: async (zipPath) => {
        assert.ok(fs.existsSync(zipPath), "downloaded zip exists before unpack");
        return makeSyntheticVerifiedPayload("2.1.0");
      },
      spawnImpl: (_py, args, opts) => {
        capturedArgs = args;
        inspectedWorkspace = {
          hasInstaller: fs.existsSync(path.join(opts.cwd, "install_webui.py")),
          hasDropbearSource: fs.existsSync(path.join(opts.cwd, "dropbear_source.py")),
          hasWebuiBin: fs.existsSync(path.join(opts.cwd, "payload", "bin", "codex_webui")),
          hasManifest: fs.existsSync(path.join(opts.cwd, "payload", "bin", "MANIFEST.txt")),
          hasFlashFree: fs.existsSync(path.join(opts.cwd, "payload", "helpers", "codex_flash_free")),
          hasMultiPatch: fs.existsSync(path.join(opts.cwd, "payload", "helpers", "hal_multiremote_patch.json")),
          hasRemotesPatch: fs.existsSync(path.join(opts.cwd, "payload", "helpers", "hal_remotes_patch.json")),
        };
        const child = new EventEmitter();
        child.stdin = { on() {}, end() {} };
        child.stdout = new EventEmitter();
        child.stderr = new EventEmitter();
        child.kill = () => {};
        setImmediate(() => {
          child.stdout.emit("data", Buffer.from("== Checking SSH ==\n  uid=0(root)\n== Building candidate inventory ==\n"));
          child.stdout.emit("data", Buffer.from("verdict=ALLOWED\n== Restarting the hub ==\n== Done ==\n"));
          child.emit("close", 0);
        });
        return child;
      },
      probeHubImpl: async ({ host, port }) => {
        probeCalls += 1;
        assert.equal(host, "192.168.0.235");
        assert.equal(port, 8080);
        return probeCalls >= 2
          ? { host, port, firmware: "4.15.600", authRequired: false }
          : null;
      },
      probePollMs: 10,
      probeWaitMs: 500,
      tmpRootDir,
      onEvent: (evt) => events.push(evt),
    });

    assert.equal(latestRes.ok, true);
    assert.equal(latestRes.version, "2.1.0");
    assert.equal(latestRes.verdict, "ALLOWED");
    assert.equal(latestRes.webUiReachable, true);
    assert.equal(probeCalls, 2);
    assert.deepEqual(inspectedWorkspace, {
      hasInstaller: true,
      hasDropbearSource: true,
      hasWebuiBin: true,
      hasManifest: true,
      hasFlashFree: true,
      hasMultiPatch: true,
      hasRemotesPatch: true,
    });
    assert.ok(capturedArgs.includes("--no-prompt"));
    assert.deepEqual(capturedArgs.slice(0, 2), ["-u", "-B"]);
    assert.ok(capturedArgs.includes("--mqtt-disabled"));
    assert.ok(capturedArgs.includes("--remove-root-tool-leftovers"));
    assert.ok(capturedArgs.includes("--dropbear-release"));
    assert.equal(capturedArgs[capturedArgs.indexOf("--dropbear-release") + 1], "v2.1.0");
    assert.ok(!capturedArgs.includes("--preflight-only"));
    assert.ok(events.some((e) => e.type === "step" && e.phase === "Checking SSH"));
    assert.ok(events.some((e) => e.type === "progress" && e.verdict === "ALLOWED"));
    assert.deepEqual(fs.readdirSync(tmpRootDir), [], "temp dir must be cleaned up on success");

    // 2. Local preflight-only run passes --preflight-only, skips :8080 requirement, and cleans up temp dir
    const localZipPlaceholder = path.join(os.tmpdir(), `fake-local-${process.pid}.zip`);
    fs.writeFileSync(localZipPlaceholder, fakeZipBytes);
    try {
      let preflightArgs = null;
      const preRes = await installFreshHub({
        source: "local",
        hubZipPath: localZipPlaceholder,
        host: "192.168.0.235",
        hubId: 20264150,
        keyPath: fakeKeyPath,
        preflightOnly: true,
        removeRootToolLeftovers: false,
        readLocalHubZipImpl: async () => makeSyntheticVerifiedPayload("2.1.0"),
        spawnImpl: (_py, args) => {
          preflightArgs = args;
          const child = new EventEmitter();
          child.stdin = { on() {}, end() {} };
          child.stdout = new EventEmitter();
          child.stderr = new EventEmitter();
          child.kill = () => {};
          setImmediate(() => {
            child.stdout.emit("data", Buffer.from("verdict=ALLOWED\n"));
            child.emit("close", 0);
          });
          return child;
        },
        probeHubImpl: async () => assert.fail("preflight-only must not require :8080 probe"),
        tmpRootDir,
      });
      assert.equal(preRes.ok, true);
      assert.equal(preRes.preflightOnly, true);
      assert.ok(preflightArgs.includes("--preflight-only"));
      assert.ok(!preflightArgs.includes("--remove-root-tool-leftovers"));
      assert.deepEqual(fs.readdirSync(tmpRootDir), [], "temp dir cleaned up after preflight-only");

      // 3. Blocked verdict / non-zero exit cleans up temp dir and reports verdict_reason
      const blockedRes = await installFreshHub({
        source: "local",
        hubZipPath: localZipPlaceholder,
        host: "192.168.0.235",
        hubId: 20264150,
        keyPath: fakeKeyPath,
        readLocalHubZipImpl: async () => makeSyntheticVerifiedPayload("2.1.0"),
        spawnImpl: () => {
          const child = new EventEmitter();
          child.stdin = { on() {}, end() {} };
          child.stdout = new EventEmitter();
          child.stderr = new EventEmitter();
          child.kill = () => {};
          setImmediate(() => {
            child.stdout.emit(
              "data",
              Buffer.from("verdict_reason=free flash 100000 < needed 900000\nverdict=BLOCKED_CAPACITY\n")
            );
            child.emit("close", 2);
          });
          return child;
        },
        tmpRootDir,
      });
      assert.equal(blockedRes.ok, false);
      assert.equal(blockedRes.verdict, "BLOCKED_CAPACITY");
      assert.match(blockedRes.error, /BLOCKED_CAPACITY.*free flash/);
      assert.deepEqual(fs.readdirSync(tmpRootDir), [], "temp dir cleaned up on blocked verdict");

      // 4. Unreachable :8080 after install returns ok=false and cleans up temp dir
      const noWebRes = await installFreshHub({
        source: "local",
        hubZipPath: localZipPlaceholder,
        host: "192.168.0.235",
        hubId: 20264150,
        keyPath: fakeKeyPath,
        readLocalHubZipImpl: async () => makeSyntheticVerifiedPayload("2.1.0"),
        spawnImpl: () => {
          const child = new EventEmitter();
          child.stdin = { on() {}, end() {} };
          child.stdout = new EventEmitter();
          child.stderr = new EventEmitter();
          child.kill = () => {};
          setImmediate(() => {
            child.stdout.emit("data", Buffer.from("verdict=ALLOWED\n"));
            child.emit("close", 0);
          });
          return child;
        },
        probeHubImpl: async () => null,
        probeWaitMs: 0,
        tmpRootDir,
      });
      assert.equal(noWebRes.ok, false);
      assert.equal(noWebRes.webUiReachable, false);
      assert.deepEqual(fs.readdirSync(tmpRootDir), [], "temp dir cleaned up when :8080 fails");

      // 5. Thrown error during zip verification still cleans up temp dir
      await assert.rejects(
        () =>
          installFreshHub({
            source: "local",
            hubZipPath: localZipPlaceholder,
            host: "192.168.0.235",
            hubId: 20264150,
            keyPath: fakeKeyPath,
            readLocalHubZipImpl: async () => {
              throw new Error("That isn't a Melodious hub zip");
            },
            tmpRootDir,
          }),
        /isn't a Melodious hub zip/
      );
      assert.deepEqual(fs.readdirSync(tmpRootDir), [], "temp dir cleaned up on thrown zip error");

      // 6. Real .zip archive unpacked on every supported platform
      if (["darwin", "win32", "linux"].includes(process.platform)) {
        const zipBuildDir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-real-zip-"));
        try {
          const top = path.join(zipBuildDir, "melodious-hub-2.2.0");
          const synth = makeSyntheticVerifiedPayload("2.2.0");
          let manifest = "";
          for (const f of synth.files) {
            fs.mkdirSync(path.dirname(path.join(top, f.rel)), { recursive: true });
            fs.writeFileSync(path.join(top, f.rel), f.body);
            if (f.rel.startsWith("payload/bin/")) {
              manifest += `${f.md5}  ${path.posix.basename(f.rel)}\n`;
            }
          }
          fs.writeFileSync(path.join(top, "payload/bin/MANIFEST.txt"), manifest);
          for (const rel of HUB_PLUGIN_PACKAGES) {
            fs.mkdirSync(path.dirname(path.join(top, rel)), { recursive: true });
            fs.writeFileSync(path.join(top, rel), "plugin package\n");
          }
          const realZip = path.join(zipBuildDir, "melodious-hub-2.2.0.zip");
          if (process.platform === "win32") {
            execFileSync(unzipCommand(realZip, zipBuildDir)[0], ["-a", "-c", "-f", realZip, "-C", zipBuildDir, "melodious-hub-2.2.0"]);
          } else if (process.platform === "linux") {
            execFileSync("python3", ["-m", "zipfile", "-c", realZip, top]);
          } else {
            execFileSync("/usr/bin/ditto", ["-c", "-k", "--keepParent", top, realZip]);
          }
          const realZipRes = await installFreshHub({
            source: "local",
            hubZipPath: realZip,
            host: "192.168.0.235",
            hubId: 20264150,
            keyPath: fakeKeyPath,
            preflightOnly: true,
            spawnImpl: () => {
              const child = new EventEmitter();
              child.stdin = { on() {}, end() {} };
              child.stdout = new EventEmitter();
              child.stderr = new EventEmitter();
              child.kill = () => {};
              setImmediate(() => {
                child.stdout.emit("data", Buffer.from("verdict=ALLOWED\n"));
                child.emit("close", 0);
              });
              return child;
            },
            tmpRootDir,
          });
          assert.equal(realZipRes.ok, true);
          assert.equal(realZipRes.version, "2.2.0");
          assert.deepEqual(fs.readdirSync(tmpRootDir), []);
        } finally {
          fs.rmSync(zipBuildDir, { recursive: true, force: true });
        }
      }
    } finally {
      fs.rmSync(localZipPlaceholder, { force: true });
    }
  } finally {
    server.close();
    fs.rmSync(fakeKeyPath, { force: true });
    fs.rmSync(tmpRootDir, { recursive: true, force: true });
  }
});

test("#509: installFreshHub installs the running app's own hub release and always hands over the SSH key", async () => {
  const tmpRootDir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-wiz-509-test-"));
  const fakeKeyPath = path.join(os.tmpdir(), `melodious-wiz-509-key-${process.pid}`);
  fs.writeFileSync(fakeKeyPath, "fake-private-key", { mode: 0o600 });
  const server = http.createServer();
  let releaseFetches = 0;
  const hubReleaseJson = (v, prerelease) => ({
    tag_name: `v${v}`,
    draft: false,
    prerelease,
    published_at: "2026-12-01T00:00:00Z",
    html_url: `https://github.com/schlambos/harmony-hub-control/releases/tag/v${v}`,
    assets: [
      {
        name: `melodious-hub-${v}.zip`,
        browser_download_url: `https://github.com/schlambos/harmony-hub-control/releases/download/v${v}/melodious-hub-${v}.zip`,
      },
    ],
  });
  try {
    server.on("request", (req, res) => {
      if (req.url === "/repos/schlambos/harmony-hub-control/releases") {
        releaseFetches += 1;
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify([
          hubReleaseJson("2.5.0", false),
          hubReleaseJson("2.6.0-rc3", true),
          hubReleaseJson("2.6.0-rc2", true),
        ]));
        return;
      }
      res.writeHead(404);
      res.end();
    });
    await new Promise((r) => server.listen(0, "127.0.0.1", r));
    const baseUrl = `http://127.0.0.1:${server.address().port}`;
    const releasesUrl = `${baseUrl}/repos/schlambos/harmony-hub-control/releases`;
    const allowUrl = (u) => u.startsWith(baseUrl) || u.startsWith("https://github.com/schlambos/harmony-hub-control/");

    const allowedChild = (capture) => (_py, args) => {
      capture.args = args;
      const child = new EventEmitter();
      child.stdin = { on() {}, end() {} };
      child.stdout = new EventEmitter();
      child.stderr = new EventEmitter();
      child.kill = () => {};
      setImmediate(() => {
        child.stdout.emit("data", Buffer.from("verdict=ALLOWED\n"));
        child.emit("close", 0);
      });
      return child;
    };
    const payloadFor = async (zipPath) => {
      const m = /melodious-hub-(.+)\.zip$/.exec(path.basename(String(zipPath)));
      return makeSyntheticVerifiedPayload(m[1]);
    };
    const runInstall = (extra) => {
      const capture = { downloads: [], args: null, zips: [] };
      return {
        capture,
        promise: installFreshHub({
          source: "latest",
          host: "192.168.0.235",
          hubId: 20264150,
          releasesUrl,
          allowUrl,
          downloadVerifiedImpl: async ({ name, dir }) => {
            capture.downloads.push(name);
            const p = path.join(dir, name);
            fs.writeFileSync(p, "PK-fake");
            return p;
          },
          readLocalHubZipImpl: async (zipPath) => {
            capture.zips.push(String(zipPath));
            return payloadFor(zipPath);
          },
          spawnImpl: allowedChild(capture),
          probeHubImpl: async ({ host, port }) => ({ host, port }),
          probeWaitMs: 100,
          probePollMs: 1,
          tmpRootDir,
          ...extra,
        }),
      };
    };

    // An rc app installs its own rc hub release, never the older stable.
    const rc = runInstall({ appVersion: "2.6.0-rc3", keyPath: fakeKeyPath });
    const rcRes = await rc.promise;
    assert.equal(rcRes.ok, true);
    assert.equal(rcRes.version, "2.6.0-rc3");
    assert.deepEqual(rc.capture.downloads, ["melodious-hub-2.6.0-rc3.zip"]);
    assert.ok(rc.capture.args.includes("--key-path"), "the exact SSH key is always handed to the installer");
    assert.equal(rc.capture.args[rc.capture.args.indexOf("--key-path") + 1], fakeKeyPath);
    assert.deepEqual(fs.readdirSync(tmpRootDir), []);

    // A stable app installs its own stable hub release.
    const stable = runInstall({ appVersion: "2.5.0", keyPath: fakeKeyPath });
    const stableRes = await stable.promise;
    assert.equal(stableRes.ok, true);
    assert.deepEqual(stable.capture.downloads, ["melodious-hub-2.5.0.zip"]);

    // No fallback to an older stable when this app's release is not published.
    const missing = runInstall({ appVersion: "2.6.0-rc9", keyPath: fakeKeyPath });
    await assert.rejects(missing.promise, /needs Melodious hub 2\.6\.0-rc9/);
    assert.deepEqual(missing.capture.downloads, [], "never downloads a different version");
    assert.equal(missing.capture.args, null, "installer never runs");

    // A hub payload bundled with the app is used when the release cannot be fetched.
    const bundledZip = path.join(tmpRootDir, "..", `melodious-hub-2.6.0-rc9-${process.pid}.zip`);
    fs.writeFileSync(bundledZip, "PK-bundled");
    try {
      const bundled = runInstall({ appVersion: "2.6.0-rc9", keyPath: fakeKeyPath, bundledHubZipPath: bundledZip });
      const bundledRes = await bundled.promise;
      assert.equal(bundledRes.ok, true);
      assert.deepEqual(bundled.capture.downloads, [], "bundled zip needs no download");
      assert.deepEqual(bundled.capture.zips, [bundledZip]);
      assert.deepEqual(fs.readdirSync(tmpRootDir), []);
    } finally {
      fs.rmSync(bundledZip, { force: true });
    }

    // With no keyPath passed, the root key is resolved and handed over.
    const resolved = runInstall({ appVersion: "2.6.0-rc3", resolveSshKeyPathImpl: () => fakeKeyPath });
    const resolvedRes = await resolved.promise;
    assert.equal(resolvedRes.ok, true);
    assert.equal(resolved.capture.args[resolved.capture.args.indexOf("--key-path") + 1], fakeKeyPath);

    // A missing key fails with the plain message before anything is fetched or run.
    const fetchesBefore = releaseFetches;
    const noKey = runInstall({ appVersion: "2.6.0-rc3", resolveSshKeyPathImpl: () => null });
    await assert.rejects(noKey.promise, /no SSH key for signing in to your hub/);
    assert.equal(noKey.capture.args, null);
    assert.equal(releaseFetches, fetchesBefore, "no release is fetched before the key check");

    // An explicit key path that does not exist fails the same plain way.
    const staleKey = runInstall({ appVersion: "2.6.0-rc3", keyPath: "/nonexistent/.ssh/harmony_owner_ed25519" });
    await assert.rejects(staleKey.promise, /no SSH key for signing in to your hub/);
    assert.equal(releaseFetches, fetchesBefore, "no release is fetched before the key check");
    assert.deepEqual(fs.readdirSync(tmpRootDir), []);
  } finally {
    server.close();
    fs.rmSync(fakeKeyPath, { force: true });
    fs.rmSync(tmpRootDir, { recursive: true, force: true });
  }

  // The wizard IPC handler tells the installer which app version is running.
  const mainFrame = { url: "melodious://app/" };
  const mainWin = { isDestroyed: () => false, webContents: { mainFrame, send() {} } };
  let seenOpts = null;
  const handlers = createWizardIpcHandlers({
    getMainWindow: () => mainWin,
    isWizardAvailable: () => true,
    appVersion: "2.6.0-rc3",
    installFreshHubImpl: async (opts) => {
      seenOpts = opts;
      return { ok: true, version: "2.6.0-rc3" };
    },
  });
  await handlers[WIZARD_CHANNELS.installHub](
    { sender: mainWin.webContents, senderFrame: mainFrame },
    { source: "latest", host: "192.168.0.235", hubId: 20264150 }
  );
  assert.equal(seenOpts.appVersion, "2.6.0-rc3");
});

test("wizard:install-hub IPC enforces sender check, isWizardAvailable, native zip dialog, and numeric hubId", async () => {
  const mainFrame = { url: "melodious://app/" };
  const mainWin = {
    isDestroyed: () => false,
    webContents: { mainFrame, send() {} },
  };
  const trustedEvent = { sender: mainWin.webContents, senderFrame: mainFrame };
  const untrustedEvent = { sender: {}, senderFrame: mainFrame };

  const gatedHandlers = createWizardIpcHandlers({
    getMainWindow: () => mainWin,
    isWizardAvailable: () => isWizardDevAvailable({ isPackaged: true, platform: "win32" }),
  });
  await assert.rejects(
    () =>
      gatedHandlers[WIZARD_CHANNELS.installHub](trustedEvent, {
        source: "latest",
        host: "192.168.0.235",
        hubId: 20264150,
      }),
    /Root Wizard dev actions are not available/
  );

  let pickedZipPath = "/Users/owner/Downloads/melodious-hub-2.1.0.zip";
  let lastInstallOpts = null;
  const handlers = createWizardIpcHandlers({
    getMainWindow: () => mainWin,
    isWizardAvailable: () => true,
    pickHubZip: async () => pickedZipPath,
    installFreshHubImpl: async (opts) => {
      lastInstallOpts = opts;
      return {
        ok: true,
        source: opts.source,
        version: "2.1.0",
        host: opts.host,
        port: 8080,
        hubId: opts.hubId,
        verdict: "ALLOWED",
        webUiReachable: true,
      };
    },
  });

  await assert.rejects(
    () =>
      handlers[WIZARD_CHANNELS.installHub](untrustedEvent, {
        source: "latest",
        host: "192.168.0.235",
        hubId: 20264150,
      }),
    /Untrusted IPC sender/
  );

  // Renderer-supplied hubZipPath and keyPath MUST be rejected
  await assert.rejects(
    () =>
      handlers[WIZARD_CHANNELS.installHub](trustedEvent, {
        source: "local",
        host: "192.168.0.235",
        hubId: 20264150,
        hubZipPath: "/etc/passwd",
      }),
    /Renderer-supplied hubZipPath is not permitted/
  );
  await assert.rejects(
    () =>
      handlers[WIZARD_CHANNELS.installHub](trustedEvent, {
        source: "latest",
        host: "192.168.0.235",
        hubId: 20264150,
        keyPath: "/etc/shadow",
      }),
    /Renderer-supplied keyPath is not permitted/
  );

  // Non-numeric / zero / negative hubId MUST be rejected
  for (const badId of ["20264150", 0, -5, null, undefined]) {
    await assert.rejects(
      () =>
        handlers[WIZARD_CHANNELS.installHub](trustedEvent, {
          source: "latest",
          host: "192.168.0.235",
          hubId: badId,
        }),
      /strictly positive integer/
    );
  }

  // Missing or invalid host MUST be rejected
  await assert.rejects(
    () =>
      handlers[WIZARD_CHANNELS.installHub](trustedEvent, {
        source: "latest",
        host: "",
        hubId: 20264150,
      }),
    /Hub IP address or hostname is required/
  );

  // Valid local install picks zip from native dialog
  const okLocal = await handlers[WIZARD_CHANNELS.installHub](trustedEvent, {
    source: "local",
    host: "192.168.0.235",
    hubId: 20264150,
  });
  assert.equal(okLocal.ok, true);
  assert.equal(lastInstallOpts.hubZipPath, "/Users/owner/Downloads/melodious-hub-2.1.0.zip");
  assert.equal(lastInstallOpts.hubId, 20264150);

  // Canceled native zip dialog returns canceled: true without calling installFreshHubImpl
  pickedZipPath = null;
  lastInstallOpts = null;
  const canceledLocal = await handlers[WIZARD_CHANNELS.installHub](trustedEvent, {
    source: "local",
    host: "192.168.0.235",
    hubId: 20264150,
  });
  assert.equal(canceledLocal.ok, false);
  assert.equal(canceledLocal.canceled, true);
  assert.equal(lastInstallOpts, null);
});

test("wizard/flow.js renders jargon-free 4-screen consumer flow, optional sub-screens, and isolated troubleshooting tools", () => {
  assert.equal(wizardFlow.parsePositiveIntInput("20264150"), 20264150);
  assert.equal(wizardFlow.parsePositiveIntInput("0"), null);
  assert.equal(wizardFlow.parsePositiveIntInput("-12"), null);
  assert.equal(wizardFlow.parsePositiveIntInput("2026abc"), null);

  assert.equal(wizardFlow.formatWifiSignalLabel(224), "Strong");
  assert.equal(wizardFlow.formatWifiSignalLabel(150), "Good");
  assert.equal(wizardFlow.formatWifiSignalLabel(80), "Fair");
  assert.equal(wizardFlow.formatWifiSecurityLabel("WPA2-PSK"), "WPA2");
  assert.equal(wizardFlow.formatWifiSecurityLabel("OPEN"), "Open");

  const forbiddenJargon = [
    /046D:C129/i,
    /\bSSDP\b/,
    /\/tde\/enable/i,
    /AutomationConfig/,
    /Dropbear/i,
    /positive integer, never a string/i,
    /stdin pipe only/i,
    /HBus :8088/i,
    /XMPP :5222/i,
    /Developer \/ Manual Step Overrides/,
    /data-wizard-manual-action=/,
    /Preflight Check Only/,
  ];
  const assertCleanConsumerHtml = (html, contextLabel) => {
    for (const pattern of forbiddenJargon) {
      assert.doesNotMatch(
        html,
        pattern,
        `Unexpected engineering jargon/control ${pattern} on ${contextLabel}`
      );
    }
  };

  const st = wizardFlow.createInitialWizardState(4150);
  assert.equal(st.remoteIdInput, "20264150");
  assert.equal(st.includeUsb, true);
  assert.equal(st.troubleshootingOpen, false);
  assert.equal(wizardFlow.computeFreshChecklistStatus(st).currentStage, 1);

  // Screen 1 initial state
  const step1Html = wizardFlow.renderWizardPage(st);
  assert.match(step1Html, /Set up your Harmony Hub/);
  assert.match(step1Html, /Already set up in the Harmony app/);
  assert.match(step1Html, /Brand new, factory reset, or bought used/);
  assert.match(step1Html, /Find My Hub/);
  assert.match(step1Html, /Can't find it\? Enter IP address/);
  assert.doesNotMatch(step1Html, /<details[^>]*id="wizardIpDisclosure"[^>]*open/);
  assert.match(step1Html, /Troubleshooting tools/);
  assert.doesNotMatch(step1Html, /Welcome to Melodious/);
  assert.doesNotMatch(step1Html, /id="wizardUseExistingConnectBtn"/);
  assertCleanConsumerHtml(step1Html, "Screen 1 initial");

  // Screen 1 in true first-run OOB mode: Welcome greeting + existing-hub escape
  const oobState = wizardFlow.createInitialWizardState(4150);
  oobState.firstRunOob = true;
  const oobHtml = wizardFlow.renderWizardPage(oobState);
  assert.match(oobHtml, /Welcome to Melodious/);
  assert.match(oobHtml, /Let's set up your Harmony Hub\. Plug it into this computer with a USB cable, or make sure it's on your Wi-Fi\./);
  assert.match(oobHtml, /id="wizardUseExistingConnectBtn"/);
  assert.match(oobHtml, /My hub already runs Melodious — Connect →/);
  assert.match(oobHtml, /Find My Hub/);
  assertCleanConsumerHtml(oobHtml, "Screen 1 first-run OOB");

  // Wizard entry cards (Connect top + Settings top share the prominent card)
  assert.match(wizardFlow.renderWizardConnectEntry({}), /class="setup-entry-card" id="openWizardConnectBtn"/);
  const settingsEntryHtml = wizardFlow.renderWizardSettingsEntry({});
  assert.match(settingsEntryHtml, /class="setup-entry-card" id="openWizardSettingsBtn"/);
  assert.match(settingsEntryHtml, /Set up or re-root a hub/);

  // Screen 1: Fresh hub found over USB on 4.15.600 -> never shows firmware card
  st.classifyResult = {
    verdict: "fresh",
    signals: {
      usb: { connected: true, preflightOk: true },
      lan: { host: "", ports: {} },
      ssdp: {},
    },
    firmwareGate: { passes: true, currentFirmware: "4.15.600" },
    mismatch: { hasMismatch: false },
  };
  const freshReadyHtml = wizardFlow.renderWizardPage(st);
  assert.match(freshReadyHtml, /Harmony Hub found over USB and ready for setup/);
  assert.match(freshReadyHtml, /Continue →/);
  assert.doesNotMatch(freshReadyHtml, /4\.15\.600/);
  assert.doesNotMatch(freshReadyHtml, /Software update needed/);
  assertCleanConsumerHtml(freshReadyHtml, "Screen 1 fresh ready");

  // Screen 1: Older firmware (< 4.15.600) -> routes to Firmware Update sub-screen
  st.classifyResult.firmwareGate = { passes: false, currentFirmware: "4.15.330" };
  const fwNeededHtml = wizardFlow.renderWizardPage(st);
  assert.match(fwNeededHtml, /Software update needed before setup/);
  assert.match(fwNeededHtml, /Continue to Update →/);
  assertCleanConsumerHtml(fwNeededHtml, "Screen 1 firmware needed");

  st.subScreen = "firmware-update";
  const fwSubHtml = wizardFlow.renderWizardPage(st);
  assert.match(fwSubHtml, /Choose Update File \(\.hfw2\)…/);
  assertCleanConsumerHtml(fwSubHtml, "Firmware Update sub-screen");
  st.subScreen = null;
  st.firmwarePassed = true;

  // Screen 1: Mismatch (picked Fresh, hub still has old setup) -> Factory Reset sub-screen
  st.intent = "fresh";
  st.classifyResult = {
    verdict: "provisioned-local",
    signals: {
      usb: { connected: true, preflightOk: true },
      lan: { host: "192.168.0.235", ports: { 5222: false, 22: false } },
      ssdp: {},
    },
    firmwareGate: { passes: true, currentFirmware: "4.15.600" },
    mismatch: { hasMismatch: true, recommendedIntent: "provisioned" },
  };
  const mismatchHtml = wizardFlow.renderWizardPage(st);
  assert.match(
    mismatchHtml,
    /This hub still has an old setup on it\. You can keep that setup or erase it to start fresh\./
  );
  assert.match(mismatchHtml, /Keep Existing Setup/);
  assert.match(mismatchHtml, /Erase Hub &amp; Start Fresh/);
  assertCleanConsumerHtml(mismatchHtml, "Screen 1 mismatch");

  st.subScreen = "factory-reset";
  const resetBeforeHtml = wizardFlow.renderWizardPage(st);
  assert.match(resetBeforeHtml, /Erase Hub/);
  assertCleanConsumerHtml(resetBeforeHtml, "Factory Reset sub-screen");

  st.factoryResetSent = true;
  const resetAfterHtml = wizardFlow.renderWizardPage(st);
  assert.match(resetAfterHtml, /Unplug the USB cable from your computer for 15 seconds\./);
  assert.match(resetAfterHtml, /Check Hub/);
  assertCleanConsumerHtml(resetAfterHtml, "Factory Reset post-erase walkthrough");
  st.subScreen = null;
  st.factoryResetSent = false;

  // Screen 1: Provisioned with XMPP closed vs XMPP open
  st.intent = "provisioned";
  const xmppClosedHtml = wizardFlow.renderWizardPage(st);
  assert.match(xmppClosedHtml, /Enable XMPP/);
  assert.match(xmppClosedHtml, /Check Again/);
  assert.match(xmppClosedHtml, /Set Up Over USB Instead/);
  assertCleanConsumerHtml(xmppClosedHtml, "Screen 1 XMPP closed");

  st.classifyResult.verdict = "provisioned-xmpp-on";
  st.classifyResult.signals.lan.ports["5222"] = true;
  const xmppOpenHtml = wizardFlow.renderWizardPage(st);
  assert.match(xmppOpenHtml, /Harmony Hub found on Wi-Fi and ready/);
  assert.match(xmppOpenHtml, /Continue →/);
  assertCleanConsumerHtml(xmppOpenHtml, "Screen 1 Provisioned ready");

  // Screen 2: Connect Wi-Fi (friendly signal labels, no raw signal numbers)
  st.step = 2;
  st.flowPath = "fresh";
  st.wifiScanned = true;
  st.wifiNetworks = [{ ssid: "LivingRoom24", encryption: "WPA2-PSK", signal_strength: 224 }];
  const step2WifiHtml = wizardFlow.renderWizardPage(st);
  assert.match(step2WifiHtml, /Connect your hub to Wi-Fi/);
  assert.match(step2WifiHtml, /WPA2 · Strong/);
  assert.doesNotMatch(step2WifiHtml, /signal 224/i);
  assert.match(step2WifiHtml, /Connect to Wi-Fi/);
  assert.doesNotMatch(step2WifiHtml, /Enter hub IP from your router/);
  assertCleanConsumerHtml(step2WifiHtml, "Screen 2 Wi-Fi");

  st.wifiConnected = true;
  st.confirmedHost = "";
  const step2ManualIpHtml = wizardFlow.renderWizardPage(st);
  assert.match(step2ManualIpHtml, /Enter hub IP from your router/);
  st.confirmedHost = "192.168.0.235";
  const step2ConnectedHtml = wizardFlow.renderWizardPage(st);
  assert.match(step2ConnectedHtml, /Connected to/);
  assert.match(step2ConnectedHtml, /Continue →/);
  assert.doesNotMatch(step2ConnectedHtml, /Enter hub IP from your router/);
  assertCleanConsumerHtml(step2ConnectedHtml, "Screen 2 Wi-Fi connected");

  // Screen 3: Unified 1-click Install Melodious + 4-item checklist + collapsed Advanced options
  st.step = 3;
  const step3InstallHtml = wizardFlow.renderWizardPage(st);
  assert.match(step3InstallHtml, /Install Melodious/);
  assert.match(step3InstallHtml, /Preparing hub for offline use…/);
  assert.match(step3InstallHtml, /Setting up local hub access…/);
  assert.match(step3InstallHtml, /Downloading and installing Melodious…/);
  assert.match(step3InstallHtml, /Restarting hub and checking connection…/);
  assert.match(step3InstallHtml, /Advanced options/);
  assert.doesNotMatch(step3InstallHtml, /<details[^>]*id="wizardAdvancedOptions"[^>]*open/);
  assertCleanConsumerHtml(step3InstallHtml, "Screen 3 Install");

  // Screen 3 error state pauses cleanly with Try Again + Show technical details toggle
  st.installChecklistFailedStep = 2;
  st.error = "Simulated USB timeout";
  st.logLines = ["== step =="];
  const step3ErrHtml = wizardFlow.renderWizardPage(st);
  assert.match(step3ErrHtml, /Try Again/);
  assert.match(step3ErrHtml, /Show technical details/);
  assert.doesNotMatch(step3ErrHtml, /Simulated USB timeout/);
  assertCleanConsumerHtml(step3ErrHtml, "Screen 3 paused error");
  st.error = "";
  st.installChecklistFailedStep = 0;

  // Screen 4: Done
  st.step = 4;
  st.installDone = true;
  st.handoffConnected = true;
  st.handoffHost = "192.168.0.235";
  const step4DoneHtml = wizardFlow.renderWizardPage(st);
  assert.match(step4DoneHtml, /Your Harmony Hub is ready!/);
  assert.match(step4DoneHtml, /Add your TV and devices/);
  assert.match(step4DoneHtml, /Create an activity/);
  assert.match(step4DoneHtml, /Pair your remote in Settings → Remotes/);
  // The cradle order, as numbered steps at the moment of pairing (#422, #402).
  assert.match(step4DoneHtml, /data-cradle-sequence/);
  assert.match(step4DoneHtml, /Lift the remote off its charging cradle/);
  assert.match(step4DoneHtml, /Set it back on the cradle, close to the hub/);
  assert.ok(step4DoneHtml.indexOf("Lift the remote off") < step4DoneHtml.indexOf("Set it back on the cradle"));
  assert.match(step4DoneHtml, /15-second Off hold/);
  assert.match(step4DoneHtml, /Open Melodious →/);
  assertCleanConsumerHtml(step4DoneHtml, "Screen 4 Done");

  // Troubleshooting view renders manual overrides ONLY when troubleshootingOpen=true
  st.troubleshootingOpen = true;
  const tsHtml = wizardFlow.renderWizardPage(st);
  assert.match(tsHtml, /data-wizard-manual-action="usb-tde-enable"/);
  assert.match(tsHtml, /data-wizard-manual-action="enable-xmpp"/);
  assert.match(tsHtml, /id="wizardTroubleshootSsidInput"/);
  assert.match(tsHtml, /id="wizardTroubleshootWifiPassInput"/);
  assert.match(tsHtml, /data-wizard-manual-action="post-root"/);
  assert.match(tsHtml, /Preflight Check Only/);
  assert.match(tsHtml, /Redact IDs/);
  assert.match(tsHtml, /id="wizardRawLogViewer"/);
});

test("runWizardBridge surfaces nested result/progress errors without a type:error event", async () => {
  const fakeSpawn = (_cmd, _args, _opts) => {
    const child = new EventEmitter();
    child.stdin = { on() {}, write() {}, end() {} };
    child.stdout = new EventEmitter();
    child.stderr = new EventEmitter();
    child.kill = () => {};
    setImmediate(() => {
      child.stdout.emit(
        "data",
        Buffer.from(
          '{"type":"progress","step":"usb-provision-verify","status":"failed","error":"getProvisionInfo verification did not report mode 3"}\n' +
            '{"type":"result","action":"usb-provision-local","ok":false,"provisionLocal":{"ok":false,"error":"getProvisionInfo verification did not report mode 3"}}\n'
        )
      );
      child.emit("close", 1);
    });
    return child;
  };
  const out = await runWizardBridge({
    action: "usb-provision-local",
    confirmAction: "usb-provision-local",
    spawnImpl: fakeSpawn,
  });
  assert.equal(out.ok, false);
  assert.match(out.error, /did not report mode 3/);

  const fakeSpawn2 = (_cmd, _args, _opts) => {
    const child = new EventEmitter();
    child.stdin = { on() {}, write() {}, end() {} };
    child.stdout = new EventEmitter();
    child.stderr = new EventEmitter();
    child.kill = () => {};
    setImmediate(() => {
      child.stdout.emit(
        "data",
        Buffer.from(
          '{"type":"result","action":"usb-flash-firmware","ok":false,"firmwareFlash":{"ok":false,"error":"skin mismatch 65 not in [106]"}}\n'
        )
      );
      child.emit("close", 1);
    });
    return child;
  };
  const out2 = await runWizardBridge({
    action: "usb-flash-firmware",
    confirmAction: "usb-flash-firmware",
    spawnImpl: fakeSpawn2,
  });
  assert.equal(out2.ok, false);
  assert.match(out2.error, /skin mismatch/);
});

test("runWizardAction gives usb-provision-local/usb-flash-firmware >=240000ms headroom and verifyTimeoutS 180 default", async () => {
  const captured = {};
  const fakeBridge = async (opts) => {
    captured[opts.action] = opts;
    return { ok: true, exitCode: 0, pythonPath: "python3", events: [], result: { ok: true } };
  };

  await runWizardAction({
    action: "usb-provision-local",
    confirmAction: "usb-provision-local",
    remoteId: 20261111,
    runBridgeImpl: fakeBridge,
  });
  assert.equal(captured["usb-provision-local"].verifyTimeoutS, 180);
  assert.ok(captured["usb-provision-local"].processTimeoutMs >= 240000);

  await runWizardAction({
    action: "usb-flash-firmware",
    confirmAction: "usb-flash-firmware",
    firmwareFile: "/tmp/4.15.600.hfw2",
    runBridgeImpl: fakeBridge,
  });
  assert.equal(captured["usb-flash-firmware"].verifyTimeoutS, 180);
  assert.ok(captured["usb-flash-firmware"].processTimeoutMs >= 240000);

  // Explicit overrides (including 0 to skip verify) are preserved
  await runWizardAction({
    action: "usb-provision-local",
    confirmAction: "usb-provision-local",
    remoteId: 20261111,
    verifyTimeoutS: 0,
    processTimeoutMs: 180000,
    runBridgeImpl: fakeBridge,
  });
  assert.equal(captured["usb-provision-local"].verifyTimeoutS, 0);

  // Melodious-installed Screen 1 keeps primary Open Melodious button plus subtle Erase & set up from scratch link
  const freshState = wizardFlow.createInitialWizardState(4150);
  freshState.classifyResult = {
    verdict: "melodious-installed",
    verdictLabel: "Melodious ready",
    verdictSummary: "ok",
    signals: { lan: { host: "192.168.0.100", ports: { 8080: true } }, usb: {}, ssdp: {} },
    firmwareGate: { passes: true },
    mismatch: {},
  };
  freshState.hostInput = "192.168.0.100";
  const step1Html = wizardFlow.renderWizardPage(freshState);
  assert.match(step1Html, /Melodious is already installed on this hub/);
  assert.match(step1Html, /Open Melodious →/);
  assert.match(step1Html, /Erase &amp; set up from scratch…/);
});

test("runWizardAction gives usb-root an idle watchdog plus a multi-minute hard ceiling, so a progressing 500+ chunk upload is never SIGKILLed mid-stream", async () => {
  const captured = {};
  const fakeBridge = async (opts) => {
    captured[opts.action] = opts;
    return { ok: true, exitCode: 0, pythonPath: "python3", events: [], result: { ok: true } };
  };

  await runWizardAction({
    action: "usb-root",
    confirmAction: "usb-root",
    host: "192.168.0.235",
    runBridgeImpl: fakeBridge,
  });
  // Idle guard trips only on a true stall (no progress), not on a slow-but-
  // steady upload; the absolute ceiling is generous enough for the whole run.
  assert.equal(captured["usb-root"].idleTimeoutMs, 120000);
  assert.ok(captured["usb-root"].processTimeoutMs >= 1200000);

  // Short read-only actions keep no idle watchdog (null).
  await runWizardAction({ action: "usb-wifi-scan", runBridgeImpl: fakeBridge });
  assert.equal(captured["usb-wifi-scan"].idleTimeoutMs, null);
});

test("detectAndClassify isolates multi-hub SSDP from USB hub and strictly honors explicit host", async () => {
  // 1. Explicit host ("192.168.0.235") ALWAYS overrides SSDP ("192.168.0.234")
  const explicitWebUiHosts = [];
  const explicitBridgeCalls = [];
  const explicitRes = await detectAndClassify({
    userIntent: "fresh",
    host: "192.168.0.235",
    skipUsb: false,
    mask: false,
    scanSsdpImpl: async () => [{ host: "192.168.0.234", webUiPort: 8080, hbusPort: 8088 }],
    probeHubImpl: async ({ host }) => {
      explicitWebUiHosts.push(host);
      return null;
    },
    runBridgeImpl: async (opts) => {
      explicitBridgeCalls.push({ host: opts.host, skipUsb: opts.skipUsb });
      return {
        ok: true,
        exitCode: 0,
        pythonPath: "python3",
        events: [],
        result: {
          ok: true,
          usb: {
            ok: true,
            connected: true,
            deviceCount: 1,
            preflight: { ok: true, hasHubId: false },
            sysinfo: { ok: true, fwVer: "4.15.600", skinDecimal: 106 },
            provisionInfo: { ok: true, provisioned: false },
            discoveryInfo: { ok: true, provisioned: false, hasIp: true, ip: "192.168.0.235" },
          },
          lan: {
            ok: true,
            host: "192.168.0.235",
            provisionInfo: { ok: true, provisioned: false },
            ports: { 8080: false, 8088: true, 5222: false, 22: false },
          },
        },
      };
    },
  });
  assert.deepEqual(explicitWebUiHosts, ["192.168.0.235"]);
  assert.deepEqual(explicitBridgeCalls, [{ host: "192.168.0.235", skipUsb: false }]);
  assert.equal(explicitRes.verdict, "fresh");
  assert.equal(wizardFlow.extractDetectedHost(explicitRes), "192.168.0.235");

  // 2. Blank host + USB connected with NO IP (fresh hub before Wi-Fi) while Hub 1 (.234) is on SSDP:
  //    MUST NOT probe .234 or merge .234's Melodious :8080/:22 into Hub 2's verdict!
  const freshUsbWebUiHosts = [];
  const freshUsbBridgeCalls = [];
  const freshUsbRes = await detectAndClassify({
    userIntent: "fresh",
    host: "",
    skipUsb: false,
    mask: false,
    scanSsdpImpl: async () => [{ host: "192.168.0.234", webUiPort: 8080, hbusPort: 8088 }],
    probeHubImpl: async ({ host }) => {
      freshUsbWebUiHosts.push(host);
      return { host, port: 8080, firmware: "4.15.600 (Melodious 2.0.0)" };
    },
    runBridgeImpl: async (opts) => {
      freshUsbBridgeCalls.push({ host: opts.host, skipUsb: opts.skipUsb });
      return {
        ok: true,
        exitCode: 0,
        pythonPath: "python3",
        events: [],
        result: {
          ok: true,
          usb: {
            ok: true,
            connected: true,
            deviceCount: 1,
            preflight: { ok: true, hasHubId: false },
            sysinfo: { ok: true, fwVer: "4.15.600", skinDecimal: 106 },
            provisionInfo: { ok: true, provisioned: false },
            discoveryInfo: { ok: true, provisioned: false, hasIp: false, ip: "" },
          },
          lan: { ok: false, skipped: true },
        },
      };
    },
  });
  assert.deepEqual(freshUsbWebUiHosts, []);
  assert.deepEqual(freshUsbBridgeCalls, [{ host: "", skipUsb: false }]);
  assert.equal(freshUsbRes.verdict, "fresh");
  assert.equal(freshUsbRes.signals.lan.host, "");
  assert.equal(wizardFlow.extractDetectedHost(freshUsbRes), "");

  // 3. Blank host + USB connected WITH discoveryInfo.ip = "192.168.0.235" while Hub 1 (.234) is on SSDP:
  //    probes USB first, then probes :8080 and LAN ports on "192.168.0.235" (never .234!)
  const usbWithIpWebUiHosts = [];
  const usbWithIpBridgeCalls = [];
  const usbWithIpRes = await detectAndClassify({
    userIntent: "fresh",
    host: "",
    skipUsb: false,
    mask: false,
    scanSsdpImpl: async () => [{ host: "192.168.0.234", webUiPort: 8080, hbusPort: 8088 }],
    probeHubImpl: async ({ host }) => {
      usbWithIpWebUiHosts.push(host);
      return null;
    },
    runBridgeImpl: async (opts) => {
      usbWithIpBridgeCalls.push({ host: opts.host, skipUsb: opts.skipUsb });
      if (!opts.skipUsb) {
        return {
          ok: true,
          exitCode: 0,
          pythonPath: "python3",
          events: [{ type: "step", step: "usb-preflight" }],
          result: {
            ok: true,
            usb: {
              ok: true,
              connected: true,
              deviceCount: 1,
              preflight: { ok: true, hasHubId: false },
              sysinfo: { ok: true, fwVer: "4.15.600", skinDecimal: 106 },
              provisionInfo: { ok: true, provisioned: false },
              discoveryInfo: { ok: true, provisioned: false, hasIp: true, ip: "192.168.0.235" },
            },
            lan: { ok: false, skipped: true },
          },
        };
      }
      return {
        ok: true,
        exitCode: 0,
        pythonPath: "python3",
        events: [{ type: "step", step: "lan-ports" }],
        result: {
          ok: true,
          usb: { ok: false, skipped: true, connected: false },
          lan: {
            ok: true,
            host: "192.168.0.235",
            provisionInfo: { ok: true, provisioned: false },
            ports: { 8080: false, 8088: true, 5222: false, 22: false },
          },
        },
      };
    },
  });
  assert.deepEqual(usbWithIpWebUiHosts, ["192.168.0.235"]);
  assert.deepEqual(usbWithIpBridgeCalls, [
    { host: "", skipUsb: false },
    { host: "192.168.0.235", skipUsb: true },
  ]);
  assert.equal(usbWithIpRes.verdict, "fresh");
  assert.equal(wizardFlow.extractDetectedHost(usbWithIpRes), "192.168.0.235");

  // 4. Blank host + USB NOT connected + single SSDP candidate ("192.168.0.234"): auto-picks .234
  const noUsbWebUiHosts = [];
  const noUsbBridgeCalls = [];
  const noUsbRes = await detectAndClassify({
    userIntent: "provisioned",
    host: "",
    skipUsb: false,
    mask: false,
    scanSsdpImpl: async () => [{ host: "192.168.0.234", webUiPort: 8080, hbusPort: 8088 }],
    probeHubImpl: async ({ host }) => {
      noUsbWebUiHosts.push(host);
      return { host, port: 8080, firmware: "4.15.600" };
    },
    runBridgeImpl: async (opts) => {
      noUsbBridgeCalls.push({ host: opts.host, skipUsb: opts.skipUsb });
      if (!opts.skipUsb) {
        return {
          ok: false,
          exitCode: 1,
          pythonPath: "python3",
          events: [],
          result: { ok: false, usb: { ok: false, connected: false, deviceCount: 0 } },
        };
      }
      return {
        ok: true,
        exitCode: 0,
        pythonPath: "python3",
        events: [],
        result: {
          ok: true,
          usb: { ok: false, skipped: true, connected: false },
          lan: {
            ok: true,
            host: "192.168.0.234",
            ports: { 8080: true, 8088: true, 5222: false, 22: true },
          },
        },
      };
    },
  });
  assert.deepEqual(noUsbWebUiHosts, ["192.168.0.234"]);
  assert.deepEqual(noUsbBridgeCalls, [
    { host: "", skipUsb: false },
    { host: "192.168.0.234", skipUsb: true },
  ]);
  assert.equal(noUsbRes.verdict, "melodious-installed");
  assert.equal(wizardFlow.extractDetectedHost(noUsbRes), "192.168.0.234");
});

test("detectHostKeyChanged, clearKnownHost, installFreshHub, and wizard:install-hub handle stale SSH known_hosts safely", async () => {
  // 1. detectHostKeyChanged extracts SHA256:... on SSH exit 255 host-key mismatch and returns false on normal errors
  const mismatchLines = [
    "== Checking SSH ==",
    "ERROR: ssh failed with exit 255",
    "stderr=@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@",
    "@    WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!     @",
    "@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@",
    "The fingerprint for the ED25519 key sent by the remote host is",
    "SHA256:iBUS0y/T7zckz4UB4K5mj8w55uLM3KczRAGKleMWb9I.",
    "Offending ED25519 key in /Users/matt/.ssh/known_hosts:45",
    "Host key verification failed.",
    "ERROR: Host key verification failed.",
  ];
  assert.deepEqual(detectHostKeyChanged(mismatchLines), {
    hostKeyChanged: true,
    fingerprint: "SHA256:iBUS0y/T7zckz4UB4K5mj8w55uLM3KczRAGKleMWb9I",
  });
  assert.deepEqual(detectHostKeyChanged(["ERROR: Host key verification failed."]), {
    hostKeyChanged: true,
    fingerprint: "",
  });
  assert.deepEqual(
    detectHostKeyChanged([
      "== Checking SSH ==",
      "ERROR: ssh: connect to host 192.168.0.235 port 22: Connection refused",
    ]),
    {
      hostKeyChanged: false,
      fingerprint: "",
    }
  );
  assert.deepEqual(detectHostKeyChanged([]), {
    hostKeyChanged: false,
    fingerprint: "",
  });

  // 2. clearKnownHost invokes native ssh-keygen with safe argv
  const execCalls = [];
  const cleared22 = await clearKnownHost({
    host: "192.168.0.235",
    execFileImpl: (bin, args, cb) => {
      execCalls.push({ bin, args });
      cb(null, "# Host 192.168.0.235 found: line 45\n", "/Users/owner/.ssh/known_hosts updated.\n");
    },
  });
  assert.deepEqual(cleared22, { ok: true, target: "192.168.0.235", removed: true });

  const cleared2222 = await clearKnownHost({
    host: "192.168.0.235",
    sshPort: 2222,
    execFileImpl: (bin, args, cb) => {
      execCalls.push({ bin, args });
      cb(new Error("exit 1"), "", "Host [192.168.0.235]:2222 not found in /Users/owner/.ssh/known_hosts\n");
    },
  });
  assert.deepEqual(cleared2222, { ok: true, target: "[192.168.0.235]:2222", removed: false });

  const missingKnownHosts = await clearKnownHost({
    host: "192.168.0.235",
    execFileImpl: (_bin, _args, cb) => {
      cb(new Error("exit 255"), "", "Cannot stat /Users/owner/.ssh/known_hosts: No such file or directory\n");
    },
  });
  assert.deepEqual(missingKnownHosts, { ok: true, target: "192.168.0.235", removed: false });

  assert.deepEqual(execCalls, [
    { bin: defaultSshKeygenPath(), args: ["-R", "192.168.0.235"] },
    { bin: defaultSshKeygenPath(), args: ["-R", "[192.168.0.235]:2222"] },
  ]);

  await assert.rejects(
    () => clearKnownHost({ host: "--option-inject", execFileImpl: () => {} }),
    /Invalid hub host/
  );
  await assert.rejects(
    () => clearKnownHost({ host: "192.168.0.235; rm -rf /", execFileImpl: () => {} }),
    /Invalid hub host/
  );

  // 3. installFreshHub default replaceStaleHostKey=false does NOT call clearKnownHost and surfaces hostKeyChanged + fingerprint
  const tmpRootDir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-wiz-kh-test-"));
  const localZip = path.join(tmpRootDir, "fake-hub.zip");
  fs.writeFileSync(localZip, Buffer.from("PK-fake", "utf8"));
  const fakeKeyPath = path.join(tmpRootDir, "harmony_owner_ed25519");
  fs.writeFileSync(fakeKeyPath, "fake-private-key", { mode: 0o600 });
  try {
    let clearCalls = 0;
    const mismatchRes = await installFreshHub({
      source: "local",
      hubZipPath: localZip,
      host: "192.168.0.235",
      hubId: 20266868,
      keyPath: fakeKeyPath,
      readLocalHubZipImpl: async () => makeSyntheticVerifiedPayload("2.0.0"),
      clearKnownHostImpl: async () => {
        clearCalls += 1;
        return { ok: true };
      },
      spawnImpl: () => {
        const child = new EventEmitter();
        child.stdin = { on() {}, end() {} };
        child.stdout = new EventEmitter();
        child.stderr = new EventEmitter();
        child.kill = () => {};
        setImmediate(() => {
          child.stdout.emit("data", Buffer.from("== Checking SSH ==\n"));
          child.stderr.emit(
            "data",
            Buffer.from(`${mismatchLines.slice(1).join("\n")}\n`)
          );
          child.emit("close", 1);
        });
        return child;
      },
      tmpRootDir,
    });
    assert.equal(clearCalls, 0, "must not clear known_hosts by default");
    assert.equal(mismatchRes.ok, false);
    assert.equal(mismatchRes.hostKeyChanged, true);
    assert.equal(
      mismatchRes.hostKeyFingerprint,
      "SHA256:iBUS0y/T7zckz4UB4K5mj8w55uLM3KczRAGKleMWb9I"
    );
    assert.match(mismatchRes.error, /SSH host key changed on 192\.168\.0\.235/);

    // When replaceStaleHostKey=true, clearKnownHost runs BEFORE install_webui.py and emits step event
    const order = [];
    const events = [];
    const refreshedRes = await installFreshHub({
      source: "local",
      hubZipPath: localZip,
      host: "192.168.0.235",
      hubId: 20266868,
      keyPath: fakeKeyPath,
      replaceStaleHostKey: true,
      preflightOnly: true,
      readLocalHubZipImpl: async () => makeSyntheticVerifiedPayload("2.0.0"),
      clearKnownHostImpl: async ({ host, sshPort }) => {
        order.push(`clear:${host}:${sshPort}`);
        return { ok: true, target: host, removed: true };
      },
      spawnImpl: () => {
        order.push("spawn:install_webui.py");
        const child = new EventEmitter();
        child.stdin = { on() {}, end() {} };
        child.stdout = new EventEmitter();
        child.stderr = new EventEmitter();
        child.kill = () => {};
        setImmediate(() => {
          child.stdout.emit("data", Buffer.from("verdict=ALLOWED\n"));
          child.emit("close", 0);
        });
        return child;
      },
      onEvent: (evt) => events.push(evt),
      tmpRootDir,
    });
    assert.equal(refreshedRes.ok, true);
    assert.deepEqual(order, ["clear:192.168.0.235:22", "spawn:install_webui.py"]);
    assert.ok(
      events.some(
        (e) =>
          e.type === "step" &&
          e.step === "install-refresh-known-host" &&
          /Refreshing saved SSH host key for 192\.168\.0\.235/.test(e.message)
      )
    );
  } finally {
    fs.rmSync(tmpRootDir, { recursive: true, force: true });
  }

  // 4. wizard:install-hub IPC forwards replaceStaleHostKey strictly as boolean
  const mainFrame = { url: "melodious://app/" };
  const mainWin = { isDestroyed: () => false, webContents: { mainFrame, send() {} } };
  const trustedEvent = { sender: mainWin.webContents, senderFrame: mainFrame };
  const forwarded = [];
  const handlers = createWizardIpcHandlers({
    getMainWindow: () => mainWin,
    isWizardAvailable: () => true,
    installFreshHubImpl: async (opts) => {
      forwarded.push(opts.replaceStaleHostKey);
      return { ok: true, version: "2.0.0" };
    },
  });
  await handlers[WIZARD_CHANNELS.installHub](trustedEvent, {
    source: "latest",
    host: "192.168.0.235",
    hubId: 20266868,
  });
  await handlers[WIZARD_CHANNELS.installHub](trustedEvent, {
    source: "latest",
    host: "192.168.0.235",
    hubId: 20266868,
    replaceStaleHostKey: true,
  });
  assert.deepEqual(forwarded, [false, true]);
});

test("Screen 3 Step 3 non-USB failures match the real error instead of blaming the USB cable, while real USB steps keep USB advice", () => {
  const extractNotice = (html) => {
    const m = /<div class="notice notice-error" id="wizardErrorNotice"[\s\S]*?<\/div>\s*<\/div>\s*(?=\s*<details)/m.exec(
      html
    );
    assert.ok(m, "expected #wizardErrorNotice in rendered Screen 3 HTML");
    return m[0];
  };
  const renderStepError = ({
    flowPath = "fresh",
    provisionedTransport = "xmpp",
    failedStep = 3,
    error = "",
    usbWedgeActive = false,
  }) => {
    const st = wizardFlow.createInitialWizardState(4150);
    st.step = 3;
    st.flowPath = flowPath;
    st.provisionedTransport = provisionedTransport;
    st.installChecklistFailedStep = failedStep;
    st.error = error;
    st.usbWedgeActive = usbWedgeActive;
    st.logLines = ["== step =="];
    const html = wizardFlow.renderWizardPage(st);
    return { html, notice: extractNotice(html) };
  };

  // 1. Older hub zip (missing files required by this app — raw, friendly, or Electron IPC-wrapped)
  for (const err of [
    "The hub zip is missing payload/bin/codex_webos, payload/bin/codex_usbeth, payload/bin/codex_dhcpd.",
    "Error invoking remote method 'wizard:install-hub': Error: The hub zip is missing payload/bin/codex_webos, payload/bin/codex_usbeth.",
    "This hub zip is older than this app (or incomplete) and is missing files this version requires: payload/bin/codex_webos. Use a hub zip matching this app's version.",
  ]) {
    const { notice } = renderStepError({ failedStep: 3, error: err });
    assert.match(notice, /older than this app/i);
    assert.match(notice, /Advanced options → Use a local \.zip file instead/);
    assert.doesNotMatch(notice, /USB cable/i);
    assert.doesNotMatch(notice, /codex_webos/, "raw file names stay hidden behind Show technical details");
  }

  // 2. Newer / mismatched hub zip (contains unknown files)
  const newerZip = renderStepError({
    failedStep: 3,
    error: "The hub zip has payload/bin/codex_future, which this app doesn't know how to install. Update this app first.",
  });
  assert.match(newerZip.notice, /Update the Melodious app/i);
  assert.match(newerZip.notice, /Advanced options → Use a local \.zip file instead/);
  assert.doesNotMatch(newerZip.notice, /USB cable/i);

  // 3. Download failure (GitHub unreachable + rate limit)
  const dl = renderStepError({
    failedStep: 3,
    error: "Couldn't reach GitHub to look up the latest Melodious hub release.",
  });
  assert.match(dl.notice, /download/i);
  assert.match(dl.notice, /GitHub/i);
  assert.match(dl.notice, /Advanced options → Use a local \.zip file instead/);
  assert.doesNotMatch(dl.notice, /USB cable/i);

  const rl = renderStepError({
    failedStep: 3,
    error: "GitHub is rate-limiting requests from this network. Try again later or choose a local hub zip.",
  });
  assert.match(rl.notice, /rate-limiting/i);
  assert.match(rl.notice, /Advanced options → Use a local \.zip file instead/);
  assert.doesNotMatch(rl.notice, /USB cable/i);

  // 4. Checksum verification failure
  const checksum = renderStepError({
    failedStep: 3,
    error: "The download doesn't match the checksum GitHub published for it. Nothing was changed.",
  });
  assert.match(checksum.notice, /checksum/i);
  assert.match(checksum.notice, /Advanced options → Use a local \.zip file instead/);
  assert.doesNotMatch(checksum.notice, /USB cable/i);

  // 5. Unpack / corrupt / wrong zip / MANIFEST mismatch
  for (const err of [
    "That isn't a Melodious hub zip: it has no melodious-hub-<version> folder.",
    "The hub zip's MANIFEST.txt doesn't match codex_webui.",
    "ditto: Couldn't read PKZip signature",
  ]) {
    const unpack = renderStepError({ failedStep: 3, error: err });
    assert.match(unpack.notice, /unpack|verify/i);
    assert.match(unpack.notice, /Advanced options → Use a local \.zip file instead/);
    assert.doesNotMatch(unpack.notice, /USB cable/i);
  }

  // 6. Step 3 SSH / LAN / preflight failure — never blames USB even on fresh flow or stale wedge
  const ssh = renderStepError({
    failedStep: 3,
    error: "install_webui.py failed with exit code 1",
    usbWedgeActive: true,
  });
  assert.doesNotMatch(ssh.notice, /USB cable/i);
  assert.doesNotMatch(ssh.html, /id="wizardUsbWedgeBanner"/);
  assert.match(ssh.notice, /local network|Wi-Fi/i);

  const cap = renderStepError({
    failedStep: 3,
    error: "Installer preflight blocked (BLOCKED_CAPACITY): insufficient free flash",
  });
  assert.match(cap.notice, /free space/i);
  assert.doesNotMatch(cap.notice, /USB cable/i);

  // 7. Step 4 post-install web UI unreachable — never blames USB
  const step4 = renderStepError({
    failedStep: 4,
    error: "Melodious 2.5.0 finished installing, but http://192.168.0.235:8080 did not answer /api/system-status.",
  });
  assert.doesNotMatch(step4.notice, /USB cable/i);
  assert.match(step4.notice, /restarting|Wi-Fi|local network/i);

  // 8. Real USB steps (Steps 1 & 2 on USB path) KEEP USB cable & 15-second wedge advice
  const step1Usb = renderStepError({
    failedStep: 1,
    error: "Could not prepare hub file access over USB.",
  });
  assert.match(step1Usb.notice, /Make sure the USB cable is firmly connected/);

  const step2Usb = renderStepError({
    failedStep: 2,
    error: "Simulated USB timeout",
  });
  assert.match(step2Usb.notice, /Make sure the USB cable is firmly connected/);

  const step1Wedge = renderStepError({
    failedStep: 1,
    error: "LTCP hbus error frame FF 08 FF 01 01",
    usbWedgeActive: true,
  });
  assert.match(step1Wedge.notice, /Unplug the USB cable from your computer for 15 seconds/);
  assert.match(step1Wedge.html, /id="wizardUsbWedgeBanner"/);

  // 9. Local input validation error at Step 1 does NOT blame USB
  const badHubId = renderStepError({
    failedStep: 1,
    error: "Custom Hub ID must be a positive whole number (for example, 20264150).",
  });
  assert.match(badHubId.notice, /Custom Hub ID/i);
  assert.doesNotMatch(badHubId.notice, /USB cable/i);

  // 10. A real timeout/stall at the USB root step (Step 2) is honest: it does
  // NOT claim the cable is loose (USB stays connected the whole upload); it
  // gives re-plug + log-location guidance instead.
  for (const error of [
    "wizard_bridge timed out after 120000 ms with no progress",
    "wizard_bridge timed out after 1200000 ms",
    "USB hbus timed out without matching response for harmony.log?put; no retry made",
  ]) {
    const timeoutNotice = renderStepError({ failedStep: 2, error }).notice;
    assert.match(timeoutNotice, /finish in time/i, error);
    assert.match(timeoutNotice, /full log/i, error);
    assert.doesNotMatch(timeoutNotice, /firmly connected/i, error);
  }
});

test("#302: a Wi-Fi scan never pre-fills the network field", () => {
  const nets = [
    { ssid: "Neighbour-2G", encryption: "WPA2-PSK" },
    { ssid: "Home-2G", encryption: "WPA2-PSK" },
  ];
  const st = wizardFlow.createInitialWizardState();
  wizardFlow.applyWifiScanResult(st, nets);
  assert.equal(st.wifiSsid, "", "the field stays empty until the user picks a network");
  assert.equal(st.wifiScanned, true);
  assert.deepEqual(st.wifiNetworks, nets);
  // What the user already typed or picked is kept.
  st.wifiSsid = "Home-2G";
  wizardFlow.applyWifiScanResult(st, nets);
  assert.equal(st.wifiSsid, "Home-2G");
  wizardFlow.applyWifiScanResult(st, null);
  assert.deepEqual(st.wifiNetworks, []);
  // Connect takes the scan through the flow model, never the first result.
  const connect = fs.readFileSync(new URL("../src/connect/connect.js", import.meta.url), "utf8");
  assert.doesNotMatch(connect, /wifiNetworks\[0\]/);
  assert.match(connect, /wizardFlow\.applyWifiScanResult\(wiz, /);
});

test("#302: the erase screen says erasing unpairs the remote", () => {
  const st = wizardFlow.createInitialWizardState();
  st.step = 1;
  st.subScreen = "factory-reset";
  const html = wizardFlow.renderWizardPage(st);
  assert.match(html, /id="wizardFactoryResetScreen"/);
  assert.match(html, /Erasing also unpairs your Harmony remote\. You can pair it again after setup finishes\./);
  assert.doesNotMatch(html, /remote is safe/);
});

test("#402: Troubleshooting USB Wi-Fi Connect has its own SSID fields, and a blank SSID gets a plain-language error", () => {
  // The rejected input from #402 was not an exotic SSID: the Troubleshooting
  // screen offered "USB Wi-Fi Connect" with no SSID field at all, so the
  // action always ran with the (empty) Screen-2 state and died in
  // validateWifiSsid with "must be 1 to 32 UTF-8 bytes".
  const st = wizardFlow.createInitialWizardState();
  st.troubleshootingOpen = true;
  st.wifiSsid = "HomeWiFi-2G";
  const html = wizardFlow.renderWizardPage(st);
  assert.match(html, /id="wizardTroubleshootSsidInput"[^>]*value="HomeWiFi-2G"/);

  const connect = fs.readFileSync(new URL("../src/connect/connect.js", import.meta.url), "utf8");
  assert.match(connect, /wizardTroubleshootSsidInput/);
  assert.match(connect, /wiz\.wifiSsid = tsSsidEl\.value/);
  assert.match(connect, /action === "usb-wifi-connect" && !wiz\.wifiSsid\.trim\(\)/);
  assert.match(connect, /Enter the Wi-Fi network name \(SSID\) above first/);
});

test("#402: guided LAN install turns XMPP on itself before LAN root", async () => {
  const connect = fs.readFileSync(new URL("../src/connect/connect.js", import.meta.url), "utf8");
  assert.match(connect, /rootAction === "lan-root-xmpp"[\s\S]{0,900}action: "enable-xmpp"/);
  assert.match(connect, /Could not turn on the hub's XMPP service/);

  const captured = {};
  const fakeBridge = async (opts) => {
    captured[opts.action] = opts;
    return { ok: true, exitCode: 0, pythonPath: "python3", events: [], result: { ok: true } };
  };
  await assert.rejects(
    () => runWizardAction({ action: "enable-xmpp", confirmAction: "enable-xmpp", runBridgeImpl: fakeBridge }),
    /host/i
  );
  await runWizardAction({
    action: "enable-xmpp",
    confirmAction: "enable-xmpp",
    host: "192.168.0.235",
    runBridgeImpl: fakeBridge,
  });
  assert.ok(captured["enable-xmpp"].processTimeoutMs >= 300000);
});

test("#402: a full 32-byte multibyte SSID is accepted, 33 bytes rejected", async () => {
  const captured = {};
  const fakeBridge = async (opts) => {
    captured[opts.action] = opts;
    return { ok: true, exitCode: 0, pythonPath: "python3", events: [], result: { ok: true } };
  };
  // 16 × "é" (2 UTF-8 bytes each) = exactly 32 bytes: the 802.11 maximum.
  await runWizardAction({
    action: "usb-wifi-connect",
    confirmAction: "usb-wifi-connect",
    ssid: "é".repeat(16),
    password: "secret-pass",
    runBridgeImpl: fakeBridge,
  });
  assert.equal(captured["usb-wifi-connect"].stdinJson.ssid, "é".repeat(16));
  await assert.rejects(
    () =>
      runWizardAction({
        action: "usb-wifi-connect",
        confirmAction: "usb-wifi-connect",
        ssid: "é".repeat(16) + "x",
        password: "secret-pass",
        runBridgeImpl: fakeBridge,
      }),
    /Invalid Wi-Fi SSID/
  );
});

test("Screen 3 discovery-wedge failure shows plain Logitech-server message without router/DNS/firewall/power-cycle advice", () => {
  const errMsg =
    "The hub is stuck waiting on Logitech's servers and did not clear in time. " +
    "Nothing on the hub was changed. Please run setup again later.";
  for (const [flowPath, provisionedTransport] of [
    ["fresh", "xmpp"],
    ["provisioned", "usb"],
    ["provisioned", "xmpp"],
  ]) {
    const st = wizardFlow.createInitialWizardState(4150);
    st.step = 3;
    st.flowPath = flowPath;
    st.provisionedTransport = provisionedTransport;
    st.installChecklistFailedStep = 2;
    st.error = errMsg;
    const html = wizardFlow.renderWizardPage(st);
    const m = /<div class="notice notice-error" id="wizardErrorNotice"[\s\S]*?<\/div>\s*<\/div>\s*(?=\s*<details)/m.exec(
      html
    );
    assert.ok(m, `expected #wizardErrorNotice for ${flowPath}/${provisionedTransport}`);
    const notice = m[0];
    assert.match(notice, /stuck waiting on Logitech(?:'|&#39;)s servers/i);
    assert.match(notice, /Nothing on the hub was changed/i);
    assert.match(notice, /run setup again later/i);
    assert.doesNotMatch(notice, /router|dns|firewall|power-cycle|power cycle|unplug|myharmony/i);
  }
});

test("a second hub never inherits the first hub's Hub ID (#428)", () => {
  // Hub 1: the wizard detected 11112222 and kept it.
  let fields = {
    hubIdHost: "192.168.1.10",
    hubIdEdited: false,
    provHubIdInput: "11112222",
    remoteIdInput: "20264150",
    detectedHubId: 11112222,
  };

  // Hub 2, same app session: the fields start clean and get hub 2's own ID.
  fields = wizardFlow.hubIdFieldsForTarget(fields, "192.168.1.11");
  assert.equal(fields.provHubIdInput, "");
  assert.equal(fields.hubIdEdited, false);
  assert.notEqual(fields.remoteIdInput, "20264150");
  fields = wizardFlow.applyDetectedHubId(fields, 33334444);
  assert.equal(fields.provHubIdInput, "33334444");
  assert.equal(fields.detectedHubId, 33334444);

  // The same hub keeps what the user typed.
  const typed = wizardFlow.applyDetectedHubId(
    { ...fields, hubIdEdited: true, provHubIdInput: "99998888" },
    33334444
  );
  assert.equal(typed.provHubIdInput, "99998888");
});

test("setup stops before writing a Hub ID that is not this hub's (#428)", () => {
  const hubs = [{ host: "192.168.1.10", hubId: "11112222", name: "Living room" }];

  // The hub being set up reports its own ID: another ID is refused.
  const wrong = wizardFlow.checkHubIdForTarget({
    hubId: 11112222,
    targetHost: "192.168.1.11",
    detectedHubId: 33334444,
    hubs,
  });
  assert.equal(wrong.ok, false);
  assert.match(wrong.reason, /is not this hub's ID/);
  assert.match(wrong.reason, /33334444/);

  // Another hub on the network already uses it: refused.
  const taken = wizardFlow.checkHubIdForTarget({
    hubId: 11112222,
    targetHost: "192.168.1.11",
    detectedHubId: null,
    hubs,
  });
  assert.equal(taken.ok, false);
  assert.match(taken.reason, /already in use by Living room/);

  // Its own ID is fine, including when the hub itself is on the list.
  const own = wizardFlow.checkHubIdForTarget({
    hubId: 33334444,
    targetHost: "192.168.1.11",
    detectedHubId: 33334444,
    hubs: [...hubs, { host: "192.168.1.11", hubId: "33334444" }],
  });
  assert.equal(own.ok, true);

  // A fresh hub that reports nothing may take an ID no other hub uses.
  const fresh = wizardFlow.checkHubIdForTarget({
    hubId: 20264150,
    targetHost: "192.168.1.11",
    detectedHubId: null,
    hubs,
  });
  assert.equal(fresh.ok, true);

  // DHCP moved this hub from .10 to .31: it reports its own ID, so the stale
  // listing of that ID at the old address must not block it.
  const moved = wizardFlow.checkHubIdForTarget({
    hubId: 11112222,
    targetHost: "192.168.1.31",
    detectedHubId: 11112222,
    hubs,
  });
  assert.equal(moved.ok, true, moved.reason);

  assert.equal(wizardFlow.checkHubIdForTarget({ hubId: "abc", targetHost: "x" }).ok, false);
});

test("before-you-start checks appear on screen 1 and screen 3 with detected state", () => {
  // Before any detection: the advice is shown, nothing claims to be found.
  const fresh = wizardFlow.createInitialWizardState();
  const byKey = (checks, key) => checks.find((c) => c.key === key);
  let checks = wizardFlow.computeBeforeYouStartChecks(fresh);
  assert.equal(byKey(checks, "usb").status, "todo");
  assert.match(byKey(checks, "usb").text, /charge-only cable/);
  assert.match(byKey(checks, "usb").text, /not through a monitor or a USB hub/);
  assert.match(byKey(checks, "usb").text, /another USB port/);
  assert.match(byKey(checks, "usb").text, /as administrator/);
  assert.match(byKey(checks, "power").text, /wall adapter/);
  assert.match(byKey(checks, "power").text, /laptop or monitor USB/);
  assert.match(byKey(checks, "install_checks").text, /Harmony-NG leftovers/);
  assert.match(byKey(checks, "install_checks").text, /free flash, free memory/);
  assert.match(byKey(checks, "install_checks").text, /Extender package/);
  assert.match(byKey(checks, "install_checks").text, /never removes the Extender/);

  const html1 = wizardFlow.renderWizardPage(fresh);
  assert.match(html1, /id="wizardBeforeYouStart"/);
  assert.match(html1, /Before you start/);
  assert.match(html1, /wall adapter/);

  // Detected over USB only: USB is ok, network is a to-do, not a failure.
  const usbOnly = wizardFlow.createInitialWizardState();
  usbOnly.classifyResult = {
    verdict: "fresh",
    signals: {
      usb: { connected: true },
      lan: { ports: { "8088": false, "8080": false } },
      ssdp: { found: false },
    },
  };
  checks = wizardFlow.computeBeforeYouStartChecks(usbOnly);
  assert.equal(byKey(checks, "usb").status, "ok");
  assert.match(byKey(checks, "usb").text, /can see the hub over USB/);
  assert.equal(byKey(checks, "network").status, "todo");
  assert.match(byKey(checks, "network").text, /does not need Wi-Fi for the first USB steps/);

  // Detected but no USB: warn with the cable advice.
  const lanOnly = wizardFlow.createInitialWizardState();
  lanOnly.classifyResult = {
    verdict: "provisioned-local",
    signals: {
      usb: { connected: false },
      lan: { ports: { "8088": true, "8080": false } },
      ssdp: { found: false },
    },
  };
  checks = wizardFlow.computeBeforeYouStartChecks(lanOnly);
  assert.equal(byKey(checks, "usb").status, "warn");
  assert.equal(byKey(checks, "network").status, "ok");
  assert.match(byKey(checks, "network").text, /reach the hub on the network/);

  // Screen 3 repeats the checks before the install starts.
  const step3 = wizardFlow.createInitialWizardState();
  step3.step = 3;
  step3.classifyResult = lanOnly.classifyResult;
  const html3 = wizardFlow.renderWizardPage(step3);
  assert.match(html3, /id="wizardBeforeYouStartInstall"/);
  assert.match(html3, /wall adapter/);
  assert.match(html3, /Extender package/);

  // No stale or fake detection: every new sentence follows the plain rules.
  for (const check of wizardFlow.computeBeforeYouStartChecks(fresh)) {
    assert.doesNotMatch(`${check.title} ${check.text}`, /!/);
    assert.doesNotMatch(`${check.title} ${check.text}`, /[\u2013\u2014\u2192]/);
  }
});
