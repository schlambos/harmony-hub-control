"use strict";
// hub-vm: headless drive of the desktop app's Update path against the VM,
// the same wiring tools/hub-vm/check.sh uses for a real hub
// (hub1-rc2-evidence/drive-reinstall.js is the Hub 1 original).
//
// It calls the desktop app's own modules unmodified:
//   desktop/src/hub-reinstall.js  reinstallHub()     (dialogs answered as a
//                                                    user clicking Update)
//   desktop/src/hub-update.js     updateHub()        (ssh + hub_update.sh)
// with host/httpPort/sshPort pointed at the QEMU user-network forwards
// (run.sh: 127.0.0.1:$HUBVM_WEB_PORT -> guest 8080,
//           127.0.0.1:$HUBVM_SSH_PORT -> guest 22).
//
//   node tools/hub-vm/drive-update.js --zip melodious-hub-2.6.0-rc3.zip
//       [--host 127.0.0.1] [--http-port 18080] [--ssh-port 12222]
//       [--key ~/.ssh/harmony_owner_ed25519]
// Exit 0 only when the update reports ok.

const path = require("node:path");
const os = require("node:os");

const HERE = path.join(__dirname);
// HUBVM_DESKTOP drives another checkout's desktop app (tools/hub-vm/matrix.sh --tree).
const DESKTOP = process.env.HUBVM_DESKTOP || path.join(HERE, "..", "..", "desktop");
const { reinstallHub } = require(path.join(DESKTOP, "src/hub-reinstall.js"));
const { findHubKey, updateHub } = require(path.join(DESKTOP, "src/hub-update.js"));
const { fetchHubVersion } = require(path.join(DESKTOP, "src/updates.js"));

function arg(name, fallback) {
  const i = process.argv.indexOf(name);
  return i >= 0 && process.argv[i + 1] ? process.argv[i + 1] : fallback;
}

const hub = {
  host: arg("--host", "127.0.0.1"),
  httpPort: Number(arg("--http-port", process.env.HUBVM_WEB_PORT || "18080")),
  sshPort: Number(arg("--ssh-port", process.env.HUBVM_SSH_PORT || "12222")),
};
const zipPath = arg("--zip", "");
const keyPath = arg("--key", findHubKey() || path.join(os.homedir(), ".ssh/harmony_owner_ed25519"));
// --force answers "Reinstall All Files" instead of "Update"/"Repair".
const force = process.argv.includes("--force");
// The pinned Dropbear as the offline copy (tools/hub-vm/matrix.sh): the VM
// has no route to GitHub, and the update must not need one to be tested.
const dropbearBody = process.env.MATRIX_DROPBEAR ? require("node:fs").readFileSync(process.env.MATRIX_DROPBEAR) : null;

if (!zipPath) {
  console.error("FAIL: --zip <melodious-hub zip> is required");
  process.exit(2);
}

const log = (...a) => console.log(new Date().toISOString(), ...a);
log("hub", JSON.stringify(hub), "key", keyPath, "zip", zipPath);

const showMessage = async (options) => {
  const buttons = options.buttons || [];
  log("DIALOG", JSON.stringify({ type: options.type, message: options.message, buttons }));
  let response;
  if (buttons.includes("Choose a Hub Zip…")) response = 1;
  else if (force && buttons.includes("Reinstall All Files")) response = buttons.indexOf("Reinstall All Files");
  else if (buttons.includes("Update")) response = 0;
  else if (buttons.includes("Install")) response = 1;
  else if (buttons.includes("Replace 1 File")) response = 1;
  else if (buttons.some((b) => /^Replace \d+ Files$/.test(b))) response = 1;
  else response = 0;
  log("DIALOG answer ->", response, buttons[response]);
  return { response };
};

(async () => {
  const result = await reinstallHub({
    hub,
    keyPath,
    keyLabel: keyPath.replace(os.homedir(), "~"),
    getHubVersion: () => fetchHubVersion({ host: hub.host, port: hub.httpPort, authHeader: null }),
    getLatestRelease: async () => ({ release: null, error: "not used: driving the local-zip path" }),
    pickZip: async () => zipPath,
    readZip: require(path.join(DESKTOP, "src/hub-update.js")).readLocalHubZip,
    update: (options) =>
      updateHub({
        ...options,
        host: hub.host,
        httpPort: hub.httpPort,
        sshPort: hub.sshPort,
        authHeader: null,
        keyPath,
        ...(dropbearBody ? { dropbearBody } : {}),
        userAgent: "Melodious hub-vm drive-update",
        onStep: (text) => log("STEP", text),
      }).catch((err) => {
        if (err && err.hubLog) log("HUBLOG\n" + err.hubLog);
        throw err;
      }),
    showMessage,
    onStart: () => log("onStart: work begins"),
  });

  log("RESULT", JSON.stringify(result, null, 2));
  process.exit(result && result.ok ? 0 : 1);
})().catch((err) => {
  log("FATAL", err && err.stack ? err.stack : String(err));
  if (err && err.hubLog) log("HUBLOG\n" + err.hubLog);
  process.exit(2);
});
