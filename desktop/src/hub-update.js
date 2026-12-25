"use strict";

// Update the hub from the desktop app, the way install_webui.py does it: over
// SSH with the owner's hub key. The app downloads the hub release from GitHub
// and checks it against the release's SHA256SUMS.txt; the hub only ever sees
// files from that zip. The hub gets no new HTTP route.
//
// On the hub, hub-update/hub_update.sh runs the installer's transaction from
// a private RAM staging folder (verify, rollback copies, .codex-new then
// rename, restart and health check, or reboot), so it finishes even if this
// computer drops off the network.

const crypto = require("node:crypto");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const zlib = require("node:zlib");
const { execFile, spawn } = require("node:child_process");
const { downloadVerified } = require("./self-update");
const { compareVersions, fetchHubVersion, isGitHubUrl } = require("./updates");

const SCRIPT_PATH = path.join(__dirname, "hub-update", "hub_update.sh");
const HUB_BREADCRUMB = "payload/scripts/codex_breadcrumb.sh";

// Where each hub payload file goes (as install_webui.py installs it) and
// whether it needs a reboot to take effect. Must match HUB_FILES in
// tools/releases/release.py (checked by a test).
const HUB_FILES = {
  "payload/bin/codex_webui": ["/data/codex/bin/codex_webui", "755", 0],
  "payload/bin/codex_hbus": ["/data/codex/bin/codex_hbus", "755", 0],
  "payload/bin/codex_hal_ltcp": ["/data/codex/bin/codex_hal_ltcp", "755", 0],
  "payload/bin/codex_bthid_keyboard": ["/data/codex/bin/codex_bthid_keyboard", "755", 0],
  "payload/bin/codex_bt_pair_agent": ["/data/codex/bin/codex_bt_pair_agent", "755", 0],
  "payload/bin/codex_ble": ["/data/codex/bin/codex_ble", "755", 0],
  "payload/bin/codex_hubd": ["/data/codex/bin/codex_hubd", "755", 0],
  "payload/bin/codex_usbeth": ["/data/codex/bin/codex_usbeth", "755", 0],
  "payload/bin/melodious-usbd": ["/data/codex/bin/melodious-usbd", "755", 0],
  "payload/bin/plugin-service": ["/data/codex/bin/plugin-service", "755", 1],
  "payload/activity/codexactivity.lua": ["/pkg/codexactivity/codexactivity.lua", "644", 1],
  "payload/mqtt/codexmqtt.lua": ["/pkg/codexmqtt/codexmqtt.lua", "644", 1],
  "payload/haautomation/haautomation.lua": ["/pkg/haautomation/haautomation.lua", "644", 1],
  "payload/bin/codex_portal": ["/data/codex/bin/codex_portal", "755", 0],
  "payload/bin/codex_dhcpd": ["/data/codex/bin/codex_dhcpd", "755", 0],
  "payload/scripts/dropbear": ["/usr/sbin/dropbear", "755", 0],
  "payload/scripts/dropbearkey": ["/usr/sbin/dropbearkey", "755", 0],
  "payload/scripts/init.sh": ["/data/codex/init.sh", "755", 1],
  "payload/scripts/offline_egress_guard.sh": ["/data/codex/offline_egress_guard.sh", "755", 1],
  "payload/scripts/recovery_ap.sh": ["/data/codex/recovery_ap.sh", "755", 1],
  "payload/scripts/ble_service.sh": ["/data/codex/ble_service.sh", "755", 1],
  "payload/scripts/hubd_service.sh": ["/data/codex/hubd_service.sh", "755", 1],
  "payload/scripts/codex_breadcrumb.sh": ["/data/codex/codex_breadcrumb.sh", "755", 1],
  "payload/scripts/usb_port_service.sh": ["/data/codex/usb_port_service.sh", "755", 1],
  "payload/scripts/bundled_plugins.sh": ["/data/codex/bundled_plugins.sh", "755", 1],
  "payload/androidtv/input-presets.json": ["/data/codex/androidtv-input-presets.json", "644", 1],
  "payload/scripts/usb_eth_service.sh": ["/data/codex/usb_eth_service.sh", "755", 1],
  "payload/modules/usb-net/r8152.ko": ["/data/codex/modules/usb-net/r8152.ko", "644", 1],
  "payload/modules/usb-net/usbnet.ko": ["/data/codex/modules/usb-net/usbnet.ko", "644", 1],
  "payload/modules/usb-net/asix.ko": ["/data/codex/modules/usb-net/asix.ko", "644", 1],
  "payload/modules/usb-net/cdc_ether.ko": ["/data/codex/modules/usb-net/cdc_ether.ko", "644", 1],
  "payload/modules/usb-net/cdc_ncm.ko": ["/data/codex/modules/usb-net/cdc_ncm.ko", "644", 1],
  "payload/modules/usb-net/ax88179_178a.ko": ["/data/codex/modules/usb-net/ax88179_178a.ko", "644", 1],
  "payload/modules/usb-net/README.md": ["/data/codex/modules/usb-net/README.md", "644", 1],
  "payload/scripts/rcS.local": ["/etc/init.d/rcS.local", "755", 1],
  "payload/scripts/netservicestarter.lua": ["/opt/luaworks/tasks/connectserver/netservicestarter.lua", "644", 1],
};
const HUB_INVENTORY_FILES = new Set(["payload/bin/MANIFEST.txt", "payload/bin/FILES"]);
// Run by the installers from the hub's RAM staging folder; never installed
// and not used here. Must match HUB_INSTALLER_HELPERS in tools/releases/release.py.
const HUB_INSTALLER_HELPERS = new Set(["payload/helpers/codex_flash_free"]);
// Older hub zips carried plugin packages, stamps and source manifests. They are
// accepted as inert files when reading an old zip, never installed. Current
// releases carry no payload/plugins files; conversion fetches from the repository.
const RETIRED_PLUGIN_ARTIFACT = /^payload\/plugins\//;
// Build-time patch inputs that release.py ships inside the hub zip (used by
// install_webui.py to patch hal; the desktop path installs the prebuilt hal
// binaries from HUB_FILES and does not consume these). They must be accepted,
// not treated as unknown. Must match HUB_PATCH_INPUTS in tools/releases/release.py.
const HUB_PATCH_INPUTS = new Set([
  "payload/helpers/hal_multiremote_patch.json",
  "payload/helpers/hal_remotes_patch.json",
]);
// Known builds of Dropbear, by MD5: version. Builds of one version are the
// same program (2025.89 with the unloaded MIPS .pdr section stripped, as
// built and as tools/hub-root ships it, and with only a plain strip, as older
// releases and harmony-hub-root ship it and the installer may have linked),
// so either counts as current. Must match DROPBEAR_BUILDS in install_webui.py.
const DROPBEAR_BUILDS = new Map([
  ["3733327fd04bca282dbf06f33da0bf6c", "2025.89"],
  ["ceabc15471be6f67f1e13fccd20a9508", "2025.89"],
]);

// Dropbear is not in the hub zip (antivirus products quarantine it there). It
// is fetched from the same release into memory, checked against the SHA-256
// pinned here, and staged on the hub only when the hub does not already run
// one of our builds. Same pin as dropbear_source.py and
// build/pins/dropbearmulti; nothing is written to this computer's disk.
const DROPBEAR_DEST = "/data/codex/bin/dropbearmulti";
const DROPBEAR_ZIP_REL = "payload/bin/dropbearmulti";
const DROPBEAR_ASSET = "dropbearmulti";
const DROPBEAR_SHA256 = "3403183654a48993dcf66d7180954c88664b7044747276b617640aebe7a43ff2";
const DROPBEAR_SIZE = 535652;
const DROPBEAR_PIN_MD5 = "ceabc15471be6f67f1e13fccd20a9508";
const DROPBEAR_DOWNLOAD_FAILED =
  "Couldn't download the Dropbear SSH server from the Melodious release. Check this computer's internet connection, then try again. You can also choose a local dropbearmulti file.";
const DROPBEAR_CHECKSUM_MISMATCH =
  "The Dropbear SSH server that was downloaded is not the build Melodious ships (SHA-256 mismatch). Nothing was used. Download Melodious again, or choose a local dropbearmulti file.";
const DROPBEAR_MISSING_ASSET =
  "The Melodious release has no Dropbear SSH server to download. Download Melodious again, or choose a local dropbearmulti file.";

/** The payload files whose copy on the hub (md5 by destination) differs. */
function changedFiles(files, current) {
  return files.filter((f) => {
    const have = current.get(f.dest);
    const version = DROPBEAR_BUILDS.get(have);
    return have !== f.md5 && !(f.dest === DROPBEAR_DEST && version !== undefined && version === DROPBEAR_BUILDS.get(f.md5));
  });
}

class HubUpdateError extends Error {}

const md5 = (buf) => crypto.createHash("md5").update(buf).digest("hex");
const sha256 = (buf) => crypto.createHash("sha256").update(buf).digest("hex");

/** Verify the pinned Dropbear bytes; refuse anything else with a plain message. */
function verifyDropbear(body) {
  if (!Buffer.isBuffer(body) || body.length !== DROPBEAR_SIZE || sha256(body) !== DROPBEAR_SHA256) {
    throw new HubUpdateError(DROPBEAR_CHECKSUM_MISMATCH);
  }
  return body;
}

/** Fetch the pinned Dropbear from the same release, in memory. */
async function fetchDropbear({ release, fetchImpl = globalThis.fetch, allowUrl = isGitHubUrl, userAgent = "Melodious" }) {
  const url = release?.assets?.[DROPBEAR_ASSET];
  if (!url) throw new HubUpdateError(DROPBEAR_MISSING_ASSET);
  if (!allowUrl(url)) throw new HubUpdateError(DROPBEAR_DOWNLOAD_FAILED);
  let res;
  try {
    // GitHub's asset URL redirects to objects.githubusercontent.com; fetch
    // follows it (the release URL itself was checked by allowUrl).
    res = await fetchImpl(url, { headers: { "User-Agent": userAgent } });
  } catch (err) {
    throw new HubUpdateError(`${DROPBEAR_DOWNLOAD_FAILED} (${err?.message || err})`);
  }
  if (!res || !res.ok) throw new HubUpdateError(`${DROPBEAR_DOWNLOAD_FAILED} (HTTP ${res?.status ?? "?"})`);
  return verifyDropbear(Buffer.from(await res.arrayBuffer()));
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

/** The key install_webui.py uses: the newest ~/.ssh/harmony_owner_* that isn't a .pub. */
function findHubKey(home = os.homedir()) {
  const dir = path.join(home, ".ssh");
  let names = [];
  try {
    names = fs.readdirSync(dir);
  } catch {
    return null;
  }
  const keys = names
    .filter((n) => n.startsWith("harmony_owner_") && !n.endsWith(".pub"))
    .map((n) => path.join(dir, n))
    .filter((p) => fs.statSync(p).isFile())
    .sort((a, b) => fs.statSync(b).mtimeMs - fs.statSync(a).mtimeMs);
  return keys[0] || null;
}

const PRIVATE_KEY_RE =
  /^-----BEGIN (?:OPENSSH |RSA |EC |DSA |ENCRYPTED )?PRIVATE KEY-----\r?\n[\s\S]+?\r?\n-----END (?:OPENSSH |RSA |EC |DSA |ENCRYPTED )?PRIVATE KEY-----$/;

/**
 * Validate a user-selected owner SSH private key and copy it into ~/.ssh/ with
 * the permissions the SSH client requires. Never puts key bytes in errors.
 */
async function importHubKey(sourcePath, { home = os.homedir(), platform = process.platform, env = process.env, runCmd = run } = {}) {
  const base = path.basename(String(sourcePath || ""));
  if (base.toLowerCase().endsWith(".pub")) {
    throw new HubUpdateError("That's the public key (.pub). Choose the private key file (harmony_owner_ed25519, without .pub) from the PC that rooted the hub.");
  }
  let stat;
  try {
    stat = fs.statSync(sourcePath);
  } catch {
    throw new HubUpdateError("Couldn't read that file. Choose the private key file (harmony_owner_ed25519) from the PC that rooted the hub.");
  }
  if (!stat.isFile()) {
    throw new HubUpdateError("Couldn't read that file. Choose the private key file (harmony_owner_ed25519) from the PC that rooted the hub.");
  }
  if (stat.size === 0 || stat.size > 65536) {
    throw new HubUpdateError("That file isn't an SSH private key. Choose the harmony_owner_ed25519 file (without .pub) from the PC that rooted the hub.");
  }
  const raw = fs.readFileSync(sourcePath);
  if (!PRIVATE_KEY_RE.test(raw.toString("utf8").trim())) {
    throw new HubUpdateError("That file isn't an SSH private key. Choose the harmony_owner_ed25519 file (without .pub) from the PC that rooted the hub.");
  }
  const destName = /^harmony_owner_[A-Za-z0-9._-]+$/.test(base) ? base : "harmony_owner_imported";
  const sshDir = path.join(home, ".ssh");
  fs.mkdirSync(sshDir, { recursive: true, mode: 0o700 });
  const dest = path.join(sshDir, destName);
  const tmpDest = path.join(sshDir, `.${destName}.${process.pid}.${Date.now()}.tmp`);
  try {
    fs.writeFileSync(tmpDest, raw, { mode: 0o600 });
    if (platform !== "win32") fs.chmodSync(tmpDest, 0o600);
    fs.renameSync(tmpDest, dest);
  } catch (err) {
    try { fs.rmSync(tmpDest, { force: true }); } catch {}
    throw err;
  }
  if (platform === "win32") {
    const user = env.USERNAME || os.userInfo().username;
    const icacls = path.win32.join(env.SystemRoot || "C:\\Windows", "System32", "icacls.exe");
    await runCmd(icacls, [dest, "/inheritance:r", "/grant:r", `${user}:(R,W)`]);
  }
  return dest;
}

function run(cmd, args) {
  return new Promise((resolve, reject) => {
    execFile(cmd, args, { maxBuffer: 1 << 20 }, (err, stdout, stderr) =>
      err ? reject(new HubUpdateError(String(stderr || err.message).trim())) : resolve(String(stdout)));
  });
}

/** System unzip: ditto on macOS, bsdtar on Windows, unzip on Linux. */
function unzipCommand(zipPath, dir, platform = process.platform, env = process.env) {
  if (platform === "win32") {
    return [path.win32.join(env.SystemRoot || "C:\\Windows", "System32", "tar.exe"), ["-x", "-f", zipPath, "-C", dir]];
  }
  if (platform === "linux") return ["/usr/bin/unzip", ["-q", zipPath, "-d", dir]];
  return ["/usr/bin/ditto", ["-x", "-k", zipPath, dir]];
}

/** The system's own ssh: Windows 10 1809 and later ship OpenSSH as ssh.exe. */
function defaultSshPath(platform = process.platform, env = process.env) {
  if (platform === "win32") return path.win32.join(env.SystemRoot || "C:\\Windows", "System32", "OpenSSH", "ssh.exe");
  return "/usr/bin/ssh";
}

const FLASH_PROBE = "payload/helpers/codex_flash_free";

/**
 * Bytes a new file takes on the hub's jffs2, as install_webui.py's
 * flash_estimate: one zlib node (level 3) per 4 KiB page, stored raw when
 * that is smaller, 68-byte node headers, a 40-byte directory entry plus the
 * name, all 4-byte aligned.
 */
function flashEstimate(body, name) {
  let total = (40 + Buffer.byteLength(name) + 3) & ~3;
  for (let at = 0; at < body.length; at += 4096) {
    const page = body.subarray(at, at + 4096);
    total += (68 + Math.min(zlib.deflateSync(page, { level: 3 }).length, page.length) + 3) & ~3;
  }
  return total;
}

/** Unpack a hub zip and read its payload. `version` null takes it from the zip's one melodious-hub-<version> folder. */
async function unpackHubZip(zipPath, version) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-hub-"));
  try {
    await run(...unzipCommand(zipPath, dir));
    if (version === null) {
      const tops = fs.readdirSync(dir).filter((n) => /^melodious-hub-\d+\.\d+\.\d+(?:-rc[1-9]\d*(?:\.\d+)?)?$/.test(n) && fs.statSync(path.join(dir, n)).isDirectory());
      if (tops.length !== 1) throw new HubUpdateError("That isn't a Melodious hub zip: it has no melodious-hub-<version> folder.");
      version = tops[0].slice("melodious-hub-".length);
    }
    const top = path.join(dir, `melodious-hub-${version}`);
    if (!fs.existsSync(top)) throw new HubUpdateError(`The hub zip has no melodious-hub-${version} folder.`);
    if (!fs.existsSync(path.join(top, "payload"))) throw new HubUpdateError("The hub zip has no payload folder.");
    const files = [];
    const walk = (rel) => {
      for (const name of fs.readdirSync(path.join(top, rel))) {
        const r = rel ? `${rel}/${name}` : name;
        const stat = fs.lstatSync(path.join(top, r));
        if (stat.isDirectory()) walk(r);
        else if (!stat.isFile()) throw new HubUpdateError(`The hub zip's ${r} isn't a plain file.`);
        else if (r.startsWith("payload/")) files.push(r);
      }
    };
    walk("payload");
    const contents = {};
    for (const rel of files) contents[rel] = fs.readFileSync(path.join(top, rel));
    for (const rel of files) {
      if (rel === DROPBEAR_ZIP_REL) continue; // an older zip; used only if the hub needs it
      if (!HUB_FILES[rel] && !HUB_INVENTORY_FILES.has(rel) && !HUB_INSTALLER_HELPERS.has(rel) && !HUB_PATCH_INPUTS.has(rel) &&
          !RETIRED_PLUGIN_ARTIFACT.test(rel)) {
        throw new HubUpdateError(`The hub zip has ${rel}, which this app doesn't know how to install. Update this app first.`);
      }
    }
    const required = Object.keys(HUB_FILES).filter(
      (rel) => rel !== HUB_BREADCRUMB || compareVersions(version, "2.6.0-rc1") >= 0,
    );
    const missing = required.filter((rel) => !contents[rel]);
    if (missing.length) {
      throw new HubUpdateError(
        `This hub zip is older than this app (or incomplete) and is missing files this version requires: ${missing.join(", ")}. Use a hub zip matching this app's version.`
      );
    }
    const manifest = contents["payload/bin/MANIFEST.txt"]?.toString("utf8") ?? "";
    for (const line of manifest.split(/\r?\n/)) {
      const m = /^([0-9a-f]{32})\s+(\S+)$/.exec(line);
      if (m && (!contents[`payload/bin/${m[2]}`] || md5(contents[`payload/bin/${m[2]}`]) !== m[1])) {
        throw new HubUpdateError(`The hub zip's MANIFEST.txt doesn't match ${m[2]}.`);
      }
    }
    const hubFiles = Object.keys(HUB_FILES).filter((rel) => contents[rel]).map((rel) => {
      const [dest, mode, reboot] = HUB_FILES[rel];
      return { rel, dest, mode, reboot, body: contents[rel], md5: md5(contents[rel]), name: rel.replace(/\//g, "_") };
    });
    // The installer's free-flash probe (#452). Carried on the list itself so
    // every caller that passes the files on passes it too.
    Object.defineProperty(hubFiles, "flashProbe", { value: contents[FLASH_PROBE] ?? null, enumerable: false });
    // Older hub zips (before 2.6.0-rc4) still carry Dropbear. Keep its bytes
    // in memory as the offline source; it is not part of the file plan.
    const zipDropbear = contents[DROPBEAR_ZIP_REL] ? verifyDropbear(contents[DROPBEAR_ZIP_REL]) : null;
    return {
      version,
      files: hubFiles,
      dropbear: zipDropbear,
    };
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

/** Read every hub payload file from the release zip (unpacked with the system's unzip). */
async function readHubPayload(zipPath, version) {
  return (await unpackHubZip(zipPath, version)).files;
}

/** The zip's Dropbear bytes (an older zip) or null, kept in memory only. */
async function readZipDropbear(zipPath, version) {
  return (await unpackHubZip(zipPath, version)).dropbear;
}

/** A hub zip the user chose: { version, files }, the version read from the zip's folder name. */
function readLocalHubZip(zipPath) {
  return unpackHubZip(zipPath, null);
}

/** One SSH command, as install_webui.py runs them; `input` goes to its stdin. */
function createSsh({ host, keyPath, port = 22, sshPath = defaultSshPath(), knownHosts = null }) {
  const base = ["-p", String(port), "-i", keyPath, "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
    "-o", "StrictHostKeyChecking=accept-new", "-o", "ConnectTimeout=10", "-o", "ServerAliveInterval=10",
    "-o", "ServerAliveCountMax=3"];
  if (knownHosts) base.push("-o", `UserKnownHostsFile=${knownHosts}`);
  return (command, { input = null, timeoutMs = 120000 } = {}) =>
    new Promise((resolve, reject) => {
      const child = spawn(sshPath, [...base, `root@${host}`, command], { stdio: ["pipe", "pipe", "pipe"] });
      let out = "";
      let err = "";
      let timedOut = false;
      const timer = setTimeout(() => { timedOut = true; child.kill("SIGKILL"); }, timeoutMs);
      child.stdout.on("data", (d) => { out += d; });
      child.stderr.on("data", (d) => { err += d; });
      child.stdin.on("error", () => {}); // a dead ssh must not crash the app with EPIPE; close reports it
      child.on("error", (e) => { clearTimeout(timer); reject(new HubUpdateError(`ssh: ${e.message}`)); });
      child.on("close", (code) => {
        clearTimeout(timer);
        if (code === 0) resolve(out);
        else if (timedOut) reject(new HubUpdateError(`ssh timed out after ${timeoutMs} ms running: ${command}`));
        else reject(new HubUpdateError(err.trim() || `ssh exited with ${code}`));
      });
      child.stdin.end(input ?? undefined);
    });
}

function friendlySshError(err) {
  const msg = String(err?.message || err);
  if (/ENOENT/.test(msg)) {
    return process.platform === "win32"
      ? "This PC has no OpenSSH client. Add it in Windows Settings under Optional features (OpenSSH Client), then try again."
      : "This computer has no ssh program.";
  }
  if (/Permission denied/i.test(msg)) return "The hub refused the SSH key. Use the key the installer uses (~/.ssh/harmony_owner_…).";
  if (/REMOTE HOST IDENTIFICATION HAS CHANGED/i.test(msg)) return "The hub's SSH identity changed since the last connection; not updating. Check ~/.ssh/known_hosts.";
  if (/timed out|No route|Connection refused|Could not resolve/i.test(msg)) return "Couldn't reach the hub over SSH (port 22).";
  return msg;
}

/** One private staging folder: in RAM (/var/volatile) or on flash (/cache). */
async function makeStage(ssh, root) {
  const made = (await ssh(
    `S=${root}/codex-update-$(date +%s)-$$; umask 077; ` +
    `mkdir -p ${root} && [ "$(cd -P ${root} && pwd -P)" = ${root} ] && ` +
    'mkdir "$S" && (mkdir "$S/files" || { rm -rf "$S"; exit 1; }) && echo "$S"'
  )).trim();
  if (!new RegExp(`^${root}/codex-update-\\d+(-\\d+)?$`).test(made)) throw new HubUpdateError(`Unexpected staging folder: ${made}`);
  return made;
}

// #453: what a 32 MB hub must be able to hold. RAM keeps 4 MiB spare (as
// install_webui.py's RAM_MARGIN_BYTES and hub_update.sh's check do) on top of
// the staged files, the rollback copies and the handoff backup; /cache flash
// keeps the jffs2 margin on top of what the files take there. Staging on
// /cache flash costs no RAM, so there the spare floor is lower (rc4 hub-VM
// gate): 1 MiB for the apply shell, SSH and the cp/mv/md5sum it forks, and
// the engine staying resident — the same floor hub_update.sh checks, so it
// is checked here too, before anything is uploaded.
const RAM_MARGIN_BYTES = 4 * 1024 * 1024;
const FLASH_STAGE_RAM_MARGIN_BYTES = 1024 * 1024;
const HANDOFF_BYTES = 256 * 1024;
const FLASH_MARGIN_BYTES = 128 * 1024;
const FLASH_MARGIN_PERCENT = 10;
const RAM_ROOT = "/var/volatile";
const CACHE_ROOT = "/cache";
// Written by hub_update.sh just before it reboots, so the app can tell a
// reboot from a stall after the RAM staging log is gone. The token is the
// stage folder's name, so a result left by an earlier update is ignored.
const UPDATE_RESULT = "/data/codex/.hub-update-result";
const RESULT_MARK = "@@codex-update-result@@";
const STAGE_GONE = "@@codex-update-stage-gone@@";
// #460: stock's software update uses /cache too. It clears /cache before a
// firmware download and writes /cache/tempOta, /cache/tempOta<version>.zip,
// then /cache/ota-update.zip. An artifact there means /cache is not ours to
// stage in, and stock's own crash logs and writes need room left afterwards.
// /cache/factoryreset stays on the list: stock hal creates it on
// sys.factoryreset "1"/"all", and the initramfs erases mtd:data and mtd:cache
// at the next boot while it is there. The trailing `:` pins the exit to 0
// when nothing is found (the loop's last test would otherwise exit 1 and read
// as "didn't answer"); the leading test keeps a missing/unsearchable /cache
// a genuine non-zero. Same probe string as install_webui.py.
const CACHE_MIN_FREE_BYTES = 1024 * 1024;
const CACHE_OTA_PROBE =
  '[ -d /cache ] && [ -x /cache ] || exit 1; '
  + 'for p in /cache/tempOta /cache/tempOta*.zip /cache/ota-update.zip /cache/ota-update-complete.zip /cache/factoryreset; do '
  + '[ -e "$p" ] && echo "ota=$p"; done; :';

const flashMargin = (estimate) => FLASH_MARGIN_BYTES + Math.floor((estimate * FLASH_MARGIN_PERCENT) / 100);

/** A RESULT line from the hub script's log. */
function parseResult(text) {
  const m = /^RESULT (\S+) ?(.*)$/m.exec(text);
  return m ? { code: m[1], text: m[2] } : null;
}

/**
 * The persistent copy hub_update.sh leaves at /data/codex/.hub-update-result
 * just before a reboot. It counts only for the staging folder this run made:
 * a result left by an earlier update must never be read as this one's.
 */
function parsePersistentResult(text, stageToken) {
  const token = /^stage (\S+)$/m.exec(text)?.[1];
  if (!token || token !== stageToken) return null;
  return parseResult(text);
}

/**
 * One poll of a running apply. A reboot clears /var/volatile, so the answer
 * also says whether the staging folder still exists and carries the result
 * hub_update.sh writes to /data just before rebooting.
 */
function parseUpdateProbe(out, stageToken) {
  const at = out.indexOf(RESULT_MARK);
  const log = at >= 0 ? out.slice(0, at) : out;
  const rest = at >= 0 ? out.slice(at + RESULT_MARK.length) : "";
  return {
    log,
    logResult: parseResult(log),
    persistentResult: parsePersistentResult(rest, stageToken),
    stageGone: rest.includes(STAGE_GONE),
  };
}

/**
 * A fresh `hub_update.sh status` read from the hub: md5s of every payload
 * destination, usable RAM, wiring and hub id. Used to confirm the files
 * really match after a reboot wiped the staging log.
 */
async function readHubStatus(ssh, script, files, stages = null) {
  const stage = await makeStage(ssh, RAM_ROOT);
  if (stages) stages.push(stage);
  try {
    await ssh(`cat > ${stage}/hub_update.sh`, { input: script });
    return await ssh(`sh ${stage}/hub_update.sh status ${files.map((f) => f.dest).join(" ")}`);
  } finally {
    await ssh(`if [ "$(cd -P ${stage} 2>/dev/null && pwd -P)" = ${stage} ]; then rm -rf ${stage}; fi`).catch(() => {});
  }
}

/**
 * The capacity planner, line for line install_webui.py capacity_placement
 * (and install_webui.ps1 Get-CapacityPlacement); tools/installer_contract_smoke.py
 * runs the same vectors through all three. costs: per changed file in install
 * order, [staged bytes, rollback bytes, bytes on /cache flash]. Returns
 * { batches: [{ idx: [..], where: "ram" | "cache" }], refused: index | null }.
 */
function capacityPlacement(costs, ramFree, cacheAvail) {
  const fits = (idx) => {
    let staged = 0;
    let rollback = 0;
    let onCache = HANDOFF_BYTES;
    for (const i of idx) { staged += costs[i][0]; rollback += costs[i][1]; onCache += costs[i][2]; }
    if (ramFree >= staged + rollback + HANDOFF_BYTES + RAM_MARGIN_BYTES) return "ram";
    if (cacheAvail !== null && ramFree >= FLASH_STAGE_RAM_MARGIN_BYTES &&
        cacheAvail >= onCache + flashMargin(onCache) + CACHE_MIN_FREE_BYTES) return "cache";
    return "";
  };
  if (!costs.length) return { batches: [], refused: null };
  const batches = [];
  let batch = [];
  let where = "";
  for (let i = 0; i < costs.length; i++) {
    const w = fits([...batch, i]);
    if (w) { batch = [...batch, i]; where = w; continue; }
    if (batch.length) batches.push({ idx: batch, where });
    const alone = fits([i]);
    if (!alone) return { batches: [], refused: i };
    batch = [i];
    where = alone;
  }
  batches.push({ idx: batch, where });
  return { batches, refused: null };
}

/** [staged, rollback, bytes on /cache] for one changed file. */
function fileCosts(f, { estimates, sizes }) {
  const old = sizes.get(f.dest) || 0;
  const est = estimates.get(f.dest);
  return [f.body.length, old, est + Math.floor((est * old) / Math.max(f.body.length, 1))];
}

/** Split the changed files into batches that each fit RAM or /cache flash: [{ files, where }], or null. */
function planBatches(changed, ctx) {
  const plan = capacityPlacement(changed.map((f) => fileCosts(f, ctx)), ctx.memfreeBytes, ctx.cacheAvail);
  if (plan.refused !== null) return null;
  return plan.batches.map((b) => ({ files: b.idx.map((i) => changed[i]), where: b.where }));
}

/**
 * Update the hub to `release`, or to `payload` ({ version, files } from
 * readLocalHubZip) with nothing downloaded. onStep(text) reports progress.
 * `force` sends every file, not only the ones that differ. confirmChange({
 * differing, total }), asked before anything is sent, may answer false to
 * leave the hub as it is. Returns { ok, alreadyCurrent?, cancelled?,
 * rebooted?, version?, total, replaced?, message }.
 *
 * #453: RAM is measured and the staging placement chosen BEFORE a single
 * file is sent. A hub that cannot hold the update in RAM stages it on /cache
 * flash instead; one that can hold neither gets it in batches, each installed
 * and verified on its own; one that cannot hold even one file is refused
 * before anything is written.
 */
async function updateHub({
  release,
  payload = null,
  force = false,
  confirmChange = null,
  host,
  httpPort = 8080,
  authHeader = null,
  keyPath,
  sshPort = 22,
  sshPath = defaultSshPath(),
  knownHosts = null,
  fetchImpl,
  allowUrl,
  userAgent = "Melodious",
  dropbearBody = null,
  onStep = () => {},
  pollMs = 2000,
  rebootWaitMs = 20000,
  uploadRetryWaitMs = 2000,
  versionProbe = () => fetchHubVersion({ host, port: httpPort, authHeader }),
}) {
  if (!keyPath) throw new HubUpdateError("No hub SSH key found. Melodious uses the installer's key, ~/.ssh/harmony_owner_….");
  const target = payload ? payload.version : release.version;
  const work = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-hubzip-"));
  const ssh = createSsh({ host, keyPath, port: sshPort, sshPath, knownHosts });
  // Every staging folder this run created, so the hub is left clean.
  const stages = [];
  let canRemoveStages = true;
  const script = fs.readFileSync(SCRIPT_PATH);
  try {
    let files;
    if (payload) {
      files = payload.files;
    } else {
      onStep("Downloading the hub software from GitHub…");
      const zip = await downloadVerified({ release, name: `melodious-hub-${target}.zip`, dir: work, fetchImpl, allowUrl, userAgent });
      const unpacked = await unpackHubZip(zip, target);
      files = unpacked.files;
    }

    // The 2.6.31 USB Ethernet modules are dead on a Linux 6.18 hub (the
    // dongle set on mtd5 supplies them): a 6.18 hub does not get them. A hub
    // whose kernel can't be read is treated as 2.x, as before.
    const kernel = (await ssh("uname -r").catch(() => "")).trim();
    if (Number(/^(\d+)\./.exec(kernel)?.[1] ?? 0) >= 6) {
      const kept = files.filter((f) => !f.rel.startsWith("payload/modules/usb-net/"));
      // The free-flash probe rides on the list itself (see unpackHubZip).
      Object.defineProperty(kept, "flashProbe", { value: files.flashProbe, enumerable: false });
      files = kept;
    }

    onStep("Connecting to the hub…");
    let statusStage;
    try {
      statusStage = await makeStage(ssh, RAM_ROOT);
    } catch (err) {
      throw new HubUpdateError(friendlySshError(err));
    }
    stages.push(statusStage);
    await ssh(`cat > ${statusStage}/hub_update.sh`, { input: script });
    const statusDests = [...files.map((f) => f.dest), DROPBEAR_DEST];
    const status = await ssh(`sh ${statusStage}/hub_update.sh status ${statusDests.join(" ")}`);
    // #575: status trims an oversized last-boot.log as the update's first
    // hub command; say what it recovered before anything is judged.
    const freedLogKb = Number(/^flash_log_freed_kb (\d+)$/m.exec(status)?.[1] ?? 0);
    if (freedLogKb > 0) {
      onStep(`Freed ${freedLogKb} KB from an oversized last-boot.log on the hub…`);
    }
    if (!/^hub_id yes$/m.test(status)) {
      throw new HubUpdateError("This hub has no Melodious setup yet. Install it once with the installer.");
    }
    if (/^melodious off$/m.test(status)) {
      throw new HubUpdateError("Melodious is turned off on this hub. Run with --turn-on to turn it back on first.");
    }
    const current = new Map();
    for (const m of status.matchAll(/^file (\S+) (\S+)$/gm)) current.set(m[2], m[1]);
    // Dropbear is fetched only when this hub does not already run one of our
    // builds. An older hub zip's copy, or a chosen local file, is the offline
    // fallback; both are checked against the pin before use.
    // Even a forced reinstall leaves a hub that already runs one of our
    // builds alone: "if the hub already has it, download nothing".
    if (!DROPBEAR_BUILDS.has(current.get(DROPBEAR_DEST))) {
      let body = dropbearBody || payload?.dropbear || null;
      if (body) {
        body = verifyDropbear(Buffer.from(body));
        onStep("Using the local Dropbear copy…");
      } else if (release) {
        onStep("Downloading Dropbear from the release (checked against SHA-256)…");
        body = await fetchDropbear({ release, fetchImpl, allowUrl, userAgent });
      } else {
        throw new HubUpdateError(
          "This hub needs Melodious's Dropbear SSH server, and this update has no GitHub release to fetch it from. " +
            "Choose a local dropbearmulti file, or update from the release on GitHub."
        );
      }
      files.push({ rel: DROPBEAR_ZIP_REL, dest: DROPBEAR_DEST, mode: "755", reboot: 0, body, md5: md5(body), name: "payload_bin_dropbearmulti" });
    }
    // #453: what a rollback copy of each destination would cost.
    const sizes = new Map();
    for (const m of status.matchAll(/^file_size (\d+) (\S+)$/gm)) sizes.set(m[2], Number(m[1]));
    const memfreeKb = Number(/^memfree_kb (\d+)$/m.exec(status)?.[1] ?? 0);
    const differing = changedFiles(files, current);
    const changed = force ? [...files] : differing;
    // Every file can match while the post-install wiring is missing (the
    // rc2 Hub 1 half-install: files installed, Dropbear links destroyed,
    // no SSH after reboot). That is not "already current": fall through
    // and run apply with an empty plan, which finishes the wiring.
    const wiringBroken = /^wiring broken$/m.test(status);
    if (!changed.length && !wiringBroken) {
      // A previous update may have finished while the repository was offline.
      // Retry its conversion even when every payload file already matches.
      onStep("Checking legacy TV plugins…");
      await ssh("sh /data/codex/bundled_plugins.sh convert || true; sh /data/codex/bundled_plugins.sh retire || true",
        { timeoutMs: 180000 }).catch(() => {});
      return { ok: true, alreadyCurrent: true, total: files.length, message: `The hub already has Melodious ${target}'s software.` };
    }
    if (confirmChange && !(await confirmChange({ differing, total: files.length }))) {
      return { ok: false, cancelled: true, total: files.length, message: "Nothing was changed on the hub." };
    }
    // codex_webui goes last, as with the installer. Files that need a reboot
    // may land in any batch: only the last batch's plan asks for the reboot,
    // so a batched install restarts the hub once, at the end.
    changed.sort((a, b) => (a.dest.endsWith("/codex_webui") ? 1 : 0) - (b.dest.endsWith("/codex_webui") ? 1 : 0));

    // Free flash on /cache, measured before anything is sent: the installer's
    // probe runs from the RAM staging folder and is never installed.
    // Linux 6.18 / Layout R mounts /cache as tmpfs in RAM or omits mtd5 cache,
    // so never stage on /cache there.
    const estimates = new Map(changed.map((f) => [f.dest, flashEstimate(f.body, `${path.posix.basename(f.dest)}.codex-new`)]));
    let cacheAvail = null;
    let cacheNote = "";
    if (/^cache_flash no$/m.test(status)) {
      cacheNote = "Linux 6.18 / Layout R has no dedicated /cache flash partition";
    } else if (files.flashProbe && changed.length) {
      await ssh(`cat > ${statusStage}/codex_flash_free && chmod 700 ${statusStage}/codex_flash_free`, { input: files.flashProbe });
      const out = await ssh(`${statusStage}/codex_flash_free ${CACHE_ROOT}`).catch(() => "");
      const m = /^flash type=(\S+) total_bytes=(\d+) free_bytes=(\d+) avail_bytes=(\d+) path=\/cache$/m.exec(out.trim());
      if (!m) {
        cacheNote = "the flash probe didn't answer for /cache";
      } else if (m[1] !== "0x72b6") {
        cacheNote = `/cache is filesystem ${m[1]}, not JFFS2 flash`;
      } else {
        cacheAvail = Number(m[4]);
      }
    }
    // #460: /cache is stock's firmware-update scratch space too. A staged
    // Logitech download (or one in progress) means /cache is not ours: stock
    // clears it before every download, which would delete the staging tree.
    // Leave stock room after staging as well (crash logs, its own writes).
    if (cacheAvail !== null) {
      const probe = await ssh(CACHE_OTA_PROBE).catch(() => null);
      const found = probe === null ? null : [...probe.matchAll(/^ota=(.+)$/gm)].map((m) => m[1]);
      if (found === null) {
        cacheNote = "the /cache update check didn't answer";
        cacheAvail = null;
      } else if (found.length) {
        cacheNote = `a Logitech firmware update is staged there (${found.join(", ")})`;
        cacheAvail = null;
      } else if (cacheAvail < CACHE_MIN_FREE_BYTES) {
        cacheNote = `only ${cacheAvail} bytes are free there; at least ${CACHE_MIN_FREE_BYTES} stay for the hub's own logs and firmware updates`;
        cacheAvail = null;
      }
    }
    const ctx = { memfreeBytes: memfreeKb * 1024, cacheAvail, estimates, sizes };
    const batches = changed.length ? planBatches(changed, ctx) : [{ files: [], where: "ram" }];
    if (!batches) {
      // Below the flash-stage floor the hub-side script would refuse after
      // the upload (rc4 hub-VM gate): say so plainly, before sending.
      if (memfreeKb < FLASH_STAGE_RAM_MARGIN_BYTES / 1024) {
        throw new HubUpdateError(
          `This hub can't hold this update: it doesn't have enough free memory for a safe update (${memfreeKb} kB free, ${FLASH_STAGE_RAM_MARGIN_BYTES / 1024} kB needed)` +
          (cacheNote ? `, and its /cache flash can't be used (${cacheNote})` : "") +
          ". Nothing was changed. Free memory on the hub (reboot it), then try again."
        );
      }
      const staged = changed.reduce((n, f) => n + f.body.length, 0);
      const rollback = changed.reduce((n, f) => n + (sizes.get(f.dest) || 0), 0);
      throw new HubUpdateError(
        `This hub can't hold this update: it needs about ${Math.ceil((staged + rollback + HANDOFF_BYTES + RAM_MARGIN_BYTES) / 1024)} kB of free memory ` +
        `(${memfreeKb} kB free) or ${cacheAvail === null ? `an unknown amount of /cache flash (${cacheNote || "no /cache"})` : Math.ceil(cacheAvail / 1024) + " kB of free /cache flash"}, ` +
        "even one file at a time. Nothing was changed. Free memory on the hub (reboot it) and space on /cache, then try again."
      );
    }
    const anyReboot = changed.some((f) => f.reboot);
    let preflightOk = false;
    let preflightPruned = false;
    if (batches.length > 1 && files.flashProbe && changed.length) {
      const flashAll = changed.map((f) => `${estimates.get(f.dest)} ${f.body.length} ${f.dest}`).join("\n") + "\n";
      await ssh(`cat > ${statusStage}/flash_all`, { input: Buffer.from(flashAll) });
      const preOut = await ssh(`sh ${statusStage}/hub_update.sh preflight ${statusStage} || true`);
      const preRes = parseResult(preOut);
      if (!preRes || preRes.code !== "ok") {
        throw new HubUpdateError(preRes?.text || "The hub doesn't have enough free flash for this update. Nothing changed.");
      }
      preflightOk = true;
      preflightPruned = /\bpruned\b/.test(preRes.text);
    }

    let rebooted = false;
    for (const [index, { files: batch, where: placement }] of batches.entries()) {
      const last = index === batches.length - 1;
      // A fresh staging folder per batch: its log is what the app polls for
      // this batch's RESULT, and its rollback copies belong to this batch.
      const stage = await makeStage(ssh, placement === "cache" ? CACHE_ROOT : RAM_ROOT);
      stages.push(stage);
      await ssh(`cat > ${stage}/hub_update.sh`, { input: script });

      onStep(batches.length > 1
        ? `Sending batch ${index + 1} of ${batches.length} (${batch.length} file${batch.length === 1 ? "" : "s"}) to the hub…`
        : `Sending ${batch.length} file${batch.length === 1 ? "" : "s"} to the hub…`);
      for (const f of batch) {
        // #456: resend just this file when the link stalls (partial removed
        // first, md5 checked after each try) instead of aborting the whole
        // update; only a link that keeps dropping stops it, saying so plainly.
        const timeoutMs = Math.max(90000, 45000 + Math.floor(f.body.length / 12));
        let lastError = null;
        const started = Date.now();
        for (let attempt = 1; attempt <= 3; attempt++) {
          try {
            await ssh(`cat > ${stage}/files/${f.name}`, { input: f.body, timeoutMs });
            const out = await ssh(`md5sum ${stage}/files/${f.name}`, { timeoutMs: 30000 });
            const got = /^([0-9a-f]{32})  /m.exec(out)?.[1];
            if (got !== f.md5) throw new HubUpdateError(`staged md5 mismatch for ${f.name} after upload`);
          } catch (err) {
            lastError = err;
            if (attempt < 3) {
              onStep(`Sending ${f.name} didn't finish (attempt ${attempt} of 3); removing the partial file and retrying…`);
              await ssh(`rm -f ${stage}/files/${f.name}`).catch(() => {});
              await sleep(uploadRetryWaitMs);
            }
            continue;
          }
          lastError = null;
          onStep(`Sent ${f.name} (${f.body.length} bytes in ${((Date.now() - started) / 1000).toFixed(2)}s)`);
          break;
        }
        if (lastError) {
          throw new HubUpdateError(
            `Sending ${f.name} to the hub failed after 3 attempts: ${lastError.message}. ` +
            "The link to the hub keeps dropping, so move the hub closer to the router or use a wired computer, then try again. Nothing changed on the hub."
          );
        }
      }
      // Only the last batch reboots, so a batched install restarts the hub once.
      const plan = batch.map((f) => `${f.md5} ${f.mode} ${last && anyReboot ? 1 : 0} ${f.name} ${f.dest}`).join("\n") + (batch.length ? "\n" : "");
      await ssh(`cat > ${stage}/plan`, { input: Buffer.from(plan) });
      // Free flash is measured on the hub, before anything is written and
      // again before every file (#452): send the installer's probe and what
      // each new file takes on flash. Without them the hub script installs
      // as it did before, deciding by whether each write fits.
      if (files.flashProbe && batch.length) {
        const estimatesText = batch.map((f) => `${f.name} ${estimates.get(f.dest)}`).join("\n") + "\n";
        await ssh(`cat > ${stage}/flash`, { input: Buffer.from(estimatesText) });
        await ssh(`cat > ${stage}/codex_flash_free && chmod 700 ${stage}/codex_flash_free`, { input: files.flashProbe });
      }
      if (preflightOk) await ssh(`cat > ${stage}/preflight-ok`, { input: Buffer.alloc(0) });
      if (preflightPruned) await ssh(`cat > ${stage}/pruned`, { input: Buffer.alloc(0) });
      if (!last) await ssh(`cat > ${stage}/no-handoff`, { input: Buffer.alloc(0) });

      onStep("Installing on the hub…");
      // The launch may already have reached the hub even if SSH reports an error.
      canRemoveStages = false;
      await ssh(`sh -c "trap '' HUP; sh ${stage}/hub_update.sh apply ${stage}" </dev/null >/dev/null 2>&1 &`);
      const stageToken = stage.slice(stage.lastIndexOf("/") + 1);
      let result = null;
      let lastStep = "";
      let hubLog = "";
      const deadline = Date.now() + 6 * 60 * 1000;
      while (!result && Date.now() < deadline) {
        await sleep(pollMs);
        let out = "";
        try {
          // A RAM staging log vanishes with the reboot it asked for, so the
          // same poll also asks for the persistent result hub_update.sh
          // leaves in /data and whether the staging folder still exists.
          out = await ssh(
            `cat ${stage}/log 2>/dev/null || true; echo ${RESULT_MARK}; cat ${UPDATE_RESULT} 2>/dev/null || true; ` +
            `if [ -d ${stage} ]; then :; else echo ${STAGE_GONE}; fi`,
            { timeoutMs: 20000 },
          );
        } catch {
          continue; // the hub keeps going on its own; try again
        }
        const probe = parseUpdateProbe(out, stageToken);
        if (probe.log) hubLog = probe.log;
        const step = [...probe.log.matchAll(/^STEP (\S+)/gm)].pop()?.[1];
        if (step && step !== lastStep) {
          lastStep = step;
          if (step === "restarting") onStep("Restarting the hub's services…");
        }
        if (probe.logResult) {
          result = probe.logResult;
        } else if (probe.persistentResult) {
          // The RAM log is already gone (the hub rebooted); this is the
          // result written to flash just before it.
          result = probe.persistentResult;
        } else if (probe.stageGone) {
          // The staging folder is gone but the log left no result behind:
          // it was wiped by the reboot. The files decide below, after the
          // hub is back.
          result = { code: "rebooted", text: "reboot" };
        }
      }
      if (!result) throw new HubUpdateError("The hub didn't finish the update in 6 minutes. Check it with the installer.");
      // A reboot clears RAM. A failed rollback needs its files for recovery.
      canRemoveStages = (result.code === "ok" && result.text === "restarted") ||
        ["refused", "nothing-changed", "rolled-back"].includes(result.code);
      if (result.code !== "ok" && result.code !== "rebooted") {
        const err = new HubUpdateError(result.text || `The hub update ended with ${result.code}.`);
        err.hubLog = hubLog; // what hub_update.sh did, for the log and Details
        throw err;
      }
      if (result.text === "reboot") {
        rebooted = true;
        onStep("The hub is restarting…");
        await sleep(rebootWaitMs);
        onStep("Waiting for the hub…");
        const until = Date.now() + 4 * 60 * 1000;
        let back = null;
        while (Date.now() < until) {
          back = await versionProbe().catch(() => null);
          if (back) break;
          await sleep(pollMs);
        }
        if (!back) {
          return { ok: false, rebooted, total: files.length, replaced: changed.length, message: "The update was installed, but the hub hasn't answered since. Give it a minute, then check it." };
        }
        // The log that said "ok reboot" lived in RAM and is gone. The
        // persistent result says the install reached its reboot, but the
        // owner's rule is to show "updated" only when the files really
        // match. Read them from the hub now that it is back.
        let verified = null;
        const verifyUntil = Date.now() + 4 * 60 * 1000;
        while (Date.now() < verifyUntil) {
          let status = null;
          try {
            status = await readHubStatus(ssh, script, files);
          } catch {
            status = null; // SSH may be a moment behind the Web UI
          }
          if (status && /^hub_id yes$/m.test(status)) {
            const current = new Map();
            for (const m of status.matchAll(/^file (\S+) (\S+)$/gm)) current.set(m[2], m[1]);
            verified = { mismatched: changedFiles(files, current), wiringBroken: /^wiring broken$/m.test(status) };
            break;
          }
          await sleep(pollMs);
        }
        if (!verified) {
          return { ok: false, rebooted, total: files.length, replaced: changed.length, message: "The update was installed, but the hub's files couldn't be checked after it restarted. Check it with the installer." };
        }
        if (verified.mismatched.length || verified.wiringBroken) {
          const names = verified.mismatched.map((f) => f.dest).join(", ");
          throw new HubUpdateError(
            "The hub restarted, but " +
            (verified.mismatched.length ? `these files don't match the update: ${names}` : "its Dropbear SSH links are not in place") +
            ". It wasn't reported as updated. Check it with the installer."
          );
        }
        // Verified: the staging folders (including a /cache one, which the
        // reboot did not clear) are no longer needed. The persistent result
        // has done its job too; leaving it would let the next run read this
        // run's answer if its own stage token ever matched.
        canRemoveStages = true;
        await ssh(`rm -f ${UPDATE_RESULT} ${UPDATE_RESULT}.tmp`).catch(() => {});
        onStep("The hub's files match the update.");
      }
    }

    onStep("Waiting for the hub…");
    const until = Date.now() + (rebooted ? 4 * 60 * 1000 : 60 * 1000);
    let version = null;
    while (Date.now() < until) {
      version = await versionProbe().catch(() => null);
      if (version) break;
      await sleep(pollMs);
    }
    if (!version) {
      return { ok: false, rebooted, total: files.length, replaced: changed.length, message: "The update was installed, but the hub hasn't answered since. Give it a minute, then check it." };
    }
    const runs = version.version || "1.2 or older";
    return {
      ok: true,
      rebooted,
      version: version.version || null,
      total: files.length,
      replaced: changed.length,
      message: changed.length
        ? `The hub was updated${rebooted ? " and restarted" : ""}. It reports Melodious ${runs}.`
        : `The hub's missing setup was finished. It reports Melodious ${runs}.`,
    };
  } finally {
    if (canRemoveStages) {
      for (const stage of stages) {
        await ssh(`if [ "$(cd -P ${stage} 2>/dev/null && pwd -P)" = ${stage} ]; then rm -rf ${stage}; fi`).catch(() => {});
      }
    }
    fs.rmSync(work, { recursive: true, force: true });
  }
}

module.exports = { CACHE_OTA_PROBE, DROPBEAR_BUILDS, DROPBEAR_DEST, DROPBEAR_SHA256, DROPBEAR_SIZE, FLASH_PROBE, FLASH_STAGE_RAM_MARGIN_BYTES, HUB_FILES, HUB_INSTALLER_HELPERS, HUB_PATCH_INPUTS, HubUpdateError, changedFiles, createSsh, defaultSshPath, fetchDropbear, flashEstimate, findHubKey, importHubKey, capacityPlacement, planBatches, readHubPayload, readLocalHubZip, readZipDropbear, unzipCommand, updateHub };
