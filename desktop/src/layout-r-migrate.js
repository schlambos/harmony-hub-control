"use strict";

// Moves a hub from stock 2.6.31 to 3.0's flash layout (Layout R), or continues
// a move that was interrupted. No screen here: the caller gets progress in onStep.
//
//   Step 0     on this computer: release checks, a verified backup, and the two
//              images built from it
//   Steps 1-3  over SSH on 2.6.31: stage recovery on mtd5, write the loader to
//              mtd1, restart into recovery
//   Steps 4-8  over HTTP in recovery: recovery, loader-r, root, data, the store
//   Step 9     restart into 3.0, confirm it, save the owner's recovery key
//
// The hub's flash is not written until all of Step 0 has passed. Every run asks
// the hub where it is; the journal is trusted only for what the hub can't tell.

const crypto = require("node:crypto");
const fs = require("node:fs");
const http = require("node:http");
const os = require("node:os");
const path = require("node:path");
const { execFile } = require("node:child_process");
const backup = require("./layout-r-backup");
const hubUpdate = require("./hub-update");
const journals = require("./layout-r-journal");
const { parseSums } = require("./self-update");
const { buildIsolatedPythonEnv, resolvePythonExecutable } = require("./wizard/bridge");

// Layout R's writable partitions (ar9330_logitech_harmony-hub.layout-r.dts).
const SIZES = { loader: 0x0f0000, recovery: 0x1b0000, root: 0x310000, data: 0x590000, store: 0x4a0000 };
const BLOCK = 0x10000;
const STORE_MAX = SIZES.store - 448 * 1024; // recovery keeps 448 KiB of the store free
const LAYOUT_R_LABELS = "u-boot loader recovery root data store mfg";
const STOCK_LABELS = backup.STOCK_PARTITIONS.map((p) => p.name).join(" ");
const MIN_STAGE_FREE_KIB = 1750; // k6-stage-recovery.c's MIN_FREE_KIB
const DATA_FLOOR_KIB = 1536;
const RAM_DIR = "/var/volatile/k6mig";
const WRITER_LOG = `${RAM_DIR}/mtdflash.log`;
const WRITER_RC = `${RAM_DIR}/mtdflash.rc`;
const RECORD = "/data/codex/layout-r-migration.json"; // written by build_migrated_mtd4.py
const HUB_TOOLS = "build/kernel6-sprint1/tools";

const TIMEOUTS = {
  connectMs: 10000,
  stallMs: 60000,
  replyMs: 600000, // recovery answers only after the whole write
  busyMs: 300000,
  writeMs: 300000, // the loader write takes about 20 s
  bootMs: 300000,
  rebootMs: 10000, // recovery goes away a second after it accepts a restart
  pollMs: 2000,
  storeBusyMs: 120000, // 3.0 has the store mounted read-only while it loads its USB dongle drivers, about 35 s after a start
  storePollMs: 5000,
};

// The unpacked hub zip is what gets built and flashed, so it must be the zip that
// was checked. A kernel only loads the packs whose SHA-256 is compiled into it.
const CHECK_RELEASE = `
import lzma, os, sys, zipfile, zlib
folder, name, *packs = sys.argv[1:]
with zipfile.ZipFile(os.path.join(folder, name)) as z:
    for i in z.infolist():
        p = os.path.join(folder, i.filename)
        if not i.is_dir() and not (os.path.isfile(p) and zlib.crc32(open(p, 'rb').read()) == i.CRC):
            sys.exit(p + ' does not match ' + name + '. Unpack it again.')
kernel = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(sys.stdin.buffer.read())
if not all(p.encode() in kernel for p in packs):
    sys.exit('This release is incomplete: its kernel and driver packs are from different builds.')
`;

/** `code` is for the caller, the message for the user. `retry`: the write may have failed partway. */
class MigrateError extends Error {
  constructor(code, message, { retry = false } = {}) {
    super(message);
    this.code = code;
    this.retry = retry;
  }
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const sha256 = (data) => crypto.createHash("sha256").update(data).digest("hex");

/** A file with its SHA-256 and, for a raw partition, the hash that partition has once 0xFF fills the rest. */
function asImage(body, size = body.length) {
  const padding = Buffer.alloc(size - body.length, 0xff);
  return { body, sha256: sha256(body), padded: crypto.createHash("sha256").update(body).update(padding).digest("hex") };
}

function isUimage(body, has, not = null) {
  if (body.length <= 64 || body.readUInt32BE(0) !== 0x27051956) return false;
  const name = body.toString("latin1", 32, 64);
  return name.includes(has) && !(not && name.includes(not));
}

/** The files in a small ustar archive, by base name. */
function readTar(buf) {
  const files = new Map();
  const field = (at, length) => buf.toString("latin1", at, at + length).replace(/\0.*$/s, "");
  for (let at = 0; at + 512 <= buf.length && buf[at] !== 0;) {
    const size = parseInt(field(at + 124, 12), 8) || 0;
    if (field(at + 156, 1) === "0") files.set(path.posix.basename(field(at, 100)), buf.subarray(at + 512, at + 512 + size));
    at += 512 + Math.ceil(size / 512) * 512;
  }
  return files;
}

function runPython(code, pythonPath, args, input) {
  return new Promise((resolve, reject) => {
    const child = execFile(pythonPath, ["-I", "-B", ...args], { env: buildIsolatedPythonEnv(), maxBuffer: 1 << 20 },
      (err, stdout, stderr) => (err
        ? reject(new MigrateError(code, String(stderr || err.message).trim().split(/\r?\n/).pop().replace(/^error: /, "")))
        : resolve(stdout)));
    child.stdin.on("error", () => {}); // the exit status reports it
    child.stdin.end(input);
  });
}

/** What a backup's manifest says, and how the journal refers to that backup. */
function readManifest(dir) {
  const manifest = fs.readFileSync(path.join(dir, "manifest.json"));
  return { ...JSON.parse(manifest), dir, folder: path.basename(dir), manifestSha256: sha256(manifest) };
}

function readPublicKey(file) {
  let text = "";
  try {
    text = fs.readFileSync(file, "utf8");
  } catch { /* reported below */ }
  const keys = text.split(/\r?\n/).filter((l) =>
    /^(ssh-(ed25519|rsa)|ecdsa-sha2-nistp(256|384|521)|sk-(ssh-ed25519|ecdsa-sha2-nistp256)@openssh\.com) /.test(l));
  if (!keys.length || text.includes("PRIVATE KEY")) throw new MigrateError("public-key", `${file} isn't an SSH public key.`);
  return Buffer.from(`${keys.join("\n")}\n`);
}

/** Read the release's files and check them against its checksums and each other. */
async function checkRelease(dir, pythonPath) {
  const bad = (text) => new MigrateError("release", text);
  const read = (name) => {
    try {
      return fs.readFileSync(path.join(dir, name));
    } catch {
      throw bad(`The release folder has no ${name}.`);
    }
  };
  const sums = parseSums(read("SHA256SUMS.txt"));
  const assets = {};
  const load = (name, size = Infinity) => {
    const body = read(name);
    assets[name] = { size: body.length, sha256: sha256(body) };
    if (assets[name].sha256 !== sums.get(name)) throw bad(`${name} doesn't match the release's checksum.`);
    if (body.length > size) throw bad(`${name} is too big for its partition.`);
    return body;
  };
  const uimage = (name, partition, has, not) => {
    const body = load(name, SIZES[partition]);
    if (!isUimage(body, has, not)) throw bad(`${name} isn't the image its name says.`);
    return asImage(body, SIZES[partition]);
  };

  const manifestBody = load("melodious-update.json");
  const { version, commit } = JSON.parse(manifestBody);
  const zip = `melodious-hub-${version}.zip`;
  load(zip);
  const stockLoader = uimage("harmony-hub-loader.uImage", "loader", "loader", "loader-r");
  const loader = uimage("harmony-hub-loader-layout-r.uImage", "loader", "loader-r");
  const recovery = uimage("harmony-hub-recovery.uImage", "recovery", "recovery");
  const core = asImage(load("k6s2-core.sqfs"));
  const dongle = asImage(load("k6s2-dongle.sqfs"));
  const stage2 = asImage(load("k6s2-layout-r-stage2.tar"));
  if (core.body.length + dongle.body.length + stage2.body.length > STORE_MAX) throw bad("The release's kernel and driver packs don't fit on the hub.");
  const kernel = readTar(stage2.body).get("kernel.uImage");
  if (!kernel || !isUimage(kernel, "k6s2-r")) throw bad("k6s2-layout-r-stage2.tar has no Layout R kernel.");
  const tools = readTar(load("k6s2-staging-tools.tar"));
  for (const name of ["k6-stage-recovery", "mtdflash", "k6-stage"]) {
    if (!tools.get(name)?.length) throw bad(`k6s2-staging-tools.tar has no ${name}.`);
  }
  load("dropbearmulti");
  await runPython("release", pythonPath, ["-c", CHECK_RELEASE, dir, zip, core.sha256, dongle.sha256], kernel.subarray(64));

  // A boot bundle is named after its SHA256SUMS file.
  const bundleSums = (body) => Buffer.from(`${sha256(body)}  kernel.uImage\n`);
  return {
    version, commit, assets, manifestBody, stockLoader, loader, recovery, core, dongle, stage2, tools,
    hubDir: path.join(dir, `melodious-hub-${version}`),
    recoverySums: bundleSums(recovery.body),
    recoveryId: sha256(bundleSums(recovery.body)),
    stage2Id: sha256(bundleSums(kernel)),
  };
}

/** Recovery's HTTP API (recovery-api.c). fetch gives up after 300 s, and a flash write can take longer. */
function createRecovery({ host, port, timeouts: t, inLayoutR }) {
  function request(method, target, file = null) {
    return new Promise((resolve, reject) => {
      const headers = { Connection: "close" };
      if (method === "POST") headers["Content-Length"] = file ? file.body.length : 0;
      if (file) headers["X-Sha256"] = file.sha256;
      const req = http.request({ host, port, method, path: target, headers, agent: false });
      let timer;
      let over = false;
      let text = "";
      const settle = (done, value) => {
        over = true;
        clearTimeout(timer);
        req.destroy();
        done(value);
      };
      const lost = (why) => settle(reject, new MigrateError("no-reply", `The hub didn't confirm ${target}: ${why}.`, { retry: true }));
      const within = (ms, why) => {
        clearTimeout(timer);
        if (!over) timer = setTimeout(lost, ms, why);
      };
      // A PC isn't always told that the hub lost its power. Once a reply is late, look for 3.0 as well, and stop waiting only
      // if this hub runs it: as long as a write goes on, however slowly, the hub is in recovery.
      const lookFor3 = async () => {
        for (let ms = t.stallMs; !over; ms = t.pollMs) {
          await new Promise((r) => { setTimeout(r, ms).unref(); }); // it mustn't keep the program open after the reply
          if (!over && await inLayoutR()) settle(reject, new MigrateError("layout-r", "The hub has started 3.0."));
        }
      };
      const send = (at) => {
        if (file && at < file.body.length) {
          within(t.stallMs, "the upload stalled");
          req.write(file.body.subarray(at, at + BLOCK), (err) => { if (!err) send(at + BLOCK); });
        } else {
          within(method === "POST" ? t.replyMs : t.stallMs, "no reply");
          req.end();
          if (method === "POST") lookFor3();
        }
      };
      within(t.connectMs, "it isn't answering");
      req.on("socket", (socket) => socket.once("connect", () => send(0)));
      req.on("error", (err) => lost(err.message));
      req.on("response", (res) => {
        res.setEncoding("utf8");
        res.on("data", (d) => { text += d; });
        res.on("error", (err) => lost(err.message));
        res.on("end", () => {
          let json = null;
          try {
            json = JSON.parse(text);
          } catch { /* a cut reply, or BusyBox's own error page */ }
          if (res.statusCode === 200 && !json) lost("its reply was cut short");
          else settle(resolve, { status: res.statusCode, json });
        });
      });
    });
  }

  const busy = () => new MigrateError("recovery-busy", "The hub stays busy. Unplug its power, plug it back in, then try again.");
  const unexpected = (target, { status, json }) =>
    new MigrateError("unexpected-reply", `The hub gave an unexpected answer to ${target} (HTTP ${status}). ${json?.error ?? ""}`.trim());

  /** Recovery's status once no write is running, with one partition's hash when `label` is given. */
  async function status(label = "") {
    const target = `/status${label && `?sha256=${label}`}`;
    const start = Date.now();
    for (;;) {
      const reply = await request("GET", target).catch(() => null);
      if (reply?.status === 200 && !reply.json.busy) {
        const { mode, layout, sha256: hash, sha256_label: hashed } = reply.json;
        if (mode !== "recovery" || layout !== "layout-r" || (label && (hashed !== label || !hash))) throw unexpected(target, reply);
        return reply.json;
      }
      if (reply && reply.status !== 200 && reply.status !== 409) throw unexpected(target, reply);
      if (!reply && await inLayoutR()) throw new MigrateError("layout-r", "The hub has started 3.0."); // run() goes on from there
      if (Date.now() - start > (reply ? t.busyMs : t.bootMs)) {
        throw reply
          ? busy()
          : new MigrateError("recovery-offline", "The hub's recovery isn't answering. Check the USB data cable, then unplug the hub's power and plug it back in.");
      }
      await sleep(t.pollMs);
    }
  }

  /** One write. Recovery must echo what `expect` says. */
  async function post(target, file, expect) {
    for (const start = Date.now(); ;) {
      const reply = await request("POST", target, file);
      const { status: code, json } = reply;
      if (code === 200 && json.ok === true && Object.entries(expect).every(([k, v]) => json[k] === v)) return;
      if (code === 409) { // another write got in first, and this one was not read
        if (Date.now() - start > t.busyMs) throw busy();
        await sleep(t.pollMs);
        await status();
        continue;
      }
      if (code === 400 || code === 403 || code === 404) throw new MigrateError("refused", `The hub refused ${target}: ${json?.error ?? `HTTP ${code}`}`);
      if (code === 500) throw new MigrateError("write-failed", `Writing ${target} failed: ${json?.error ?? "HTTP 500"}`, { retry: true });
      throw unexpected(target, reply);
    }
  }

  return { request, status, post, hash: async (label) => (await status(label)).sha256 };
}

class Migration {
  constructor({
    host, port = 22, keyPath = hubUpdate.findHubKey(), sshPath, knownHosts = null,
    recoveryHost = "192.168.76.1", recoveryPort = 80,
    releaseDir, backupBaseDir = backup.defaultBackupBaseDir(), migrationDir = null,
    pythonPath = resolvePythonExecutable(), userPublicKeyPath = `${keyPath}.pub`,
    onStep = () => {}, timeouts = {}, networkInterfaces = os.networkInterfaces,
  }) {
    const target = { host, port, keyPath, sshPath, knownHosts };
    this.t = { ...TIMEOUTS, ...timeouts };
    this.transport = backup.createBinarySsh(target); // also refuses a bad host, port or key
    this.ssh = hubUpdate.createSsh(target);
    this.recovery = createRecovery({ host: recoveryHost, port: recoveryPort, timeouts: this.t, inLayoutR: () => this.inLayoutR() });
    Object.assign(this, { host, keyPath, releaseDir, backupBaseDir, pythonPath, userPublicKeyPath, onStep, networkInterfaces });
    const chosen = migrationDir && path.resolve(migrationDir); // the backup folder will do too
    this.dir = chosen && !chosen.endsWith(journals.SUFFIX) ? journals.migrationDirFor(chosen) : chosen;
    this.sha256sum = "sha256sum";
    this.journal = null;
    this.unlock = () => {};
  }

  // ---------------------------------------------------------------- progress

  say(text) {
    if (this.journal) journals.logEvent(this.dir, text);
    this.onStep({ text });
  }

  status(step) {
    return this.journal.steps[step].status;
  }

  mark(step, status, evidence) {
    const entry = this.journal.steps[step];
    entry.status = status;
    entry[`${status}At`] = new Date().toISOString();
    if (status === "started") entry.attempts++;
    if (evidence) entry.evidence = evidence;
    if (step === "store" && status === "started") {
      for (const undone of ["core", "dongle", "stage2"]) this.journal.steps[undone].status = "pending";
    }
    journals.saveJournal(this.dir, this.journal);
    journals.logEvent(this.dir, `${step} ${status}`);
    this.onStep({ step, status });
  }

  // ---------------------------------------------------------------- where the hub is

  async readSystem() {
    const out = await this.ssh("cat /proc/sys/kernel/osrelease /proc/mtd", { timeoutMs: 30000 });
    const labels = [...out.matchAll(/^mtd\d+:.*"([^"]*)"$/gm)].map((m) => m[1]).join(" ");
    const mfg = await this.transport.exec("cat /dev/mtd6ro 2>/dev/null || cat /dev/mtd6", { timeoutMs: 30000 });
    return { kernel: out.split("\n")[0], labels, mfg: sha256(mfg.stdout) };
  }

  /** Ask both addresses. state is stock, recovery, layout-r or none. */
  async probe() {
    const [reply, system] = await Promise.all([
      this.recovery.request("GET", "/status").catch(() => null),
      this.readSystem().catch((error) => ({ error })),
    ]);
    if (reply?.json?.mode === "recovery") return { state: "recovery", mfg: await this.recovery.hash("mfg") };
    if (system.error) return { state: "none", error: system.error };
    if (system.labels === STOCK_LABELS) return { state: "stock", mfg: system.mfg };
    if (system.labels === LAYOUT_R_LABELS && /^6\.18\b/.test(system.kernel)) return { state: "layout-r", mfg: system.mfg };
    throw new MigrateError("layout", "This hub's flash layout isn't one Melodious can move.");
  }

  /** Asked while recovery is silent: once stage-2 is written, a hub that loses power starts 3.0 instead. */
  async inLayoutR() {
    if (!this.journal || this.status("stage2") === "pending") return false;
    const { kernel, labels, mfg } = await this.readSystem().catch(() => ({}));
    // Recovery's own SSH shows the same partitions, if its address was given as the hub's.
    return labels === LAYOUT_R_LABELS && !kernel.endsWith("-recovery") && mfg === this.journal.hub.mtd6Sha256;
  }

  async waitForHub(ms) {
    for (const until = Date.now() + ms; ; await sleep(this.t.pollMs)) {
      const live = await this.probe();
      if (live.state !== "none" || Date.now() >= until) return live;
    }
  }

  checkHub(mfg) {
    if (mfg !== this.journal.hub.mtd6Sha256) throw new MigrateError("wrong-hub", "This isn't the hub you backed up. Nothing was changed on it.");
  }

  /** Folders of moves in progress beside the backups: this hub's, or any hub's when `live` is empty. */
  unfinished(live) {
    const names = fs.existsSync(this.backupBaseDir) ? fs.readdirSync(this.backupBaseDir) : [];
    const moves = names.filter((n) => n.endsWith(journals.SUFFIX)).flatMap((n) => {
      const dir = path.join(this.backupBaseDir, n);
      const journal = journals.readJournal(dir);
      const saved = (file) => fs.readFileSync(path.join(journals.backupDirOf(dir), file));
      try {
        return [{ dir, steps: journal?.steps, mfg: sha256(saved("mtd6.bin")), at: journal?.createdAt ?? JSON.parse(saved("manifest.json")).createdAt }];
      } catch {
        return []; // its backup is gone
      }
    });
    return moves.filter(({ steps, mfg, at }) => {
      // A new move only starts once the one before is over, so of one hub's moves only the latest can be going on.
      if ((live.mfg && mfg !== live.mfg) || moves.some((m) => m.mfg === mfg && m.at > at)) return false;
      // A finished one is over too: openRun says so if the hub is in recovery all the same.
      if (steps?.["recovery-key"].status === "done" && live.state !== "recovery") return false;
      // One that wrote nothing yet starts over with a new backup.
      if (steps?.["stage-recovery"].status === "pending") return false;
      // On 2.6.31, so is one that got as far as writing recovery: the hub was restored to stock since.
      return !(live.state === "stock" && steps && steps.recovery.status !== "pending");
    }).map((m) => m.dir);
  }

  // ---------------------------------------------------------------- backup and journal

  /** Re-check a saved backup, and that it is of a hub this can move. */
  openBackup(dir) {
    const res = backup.verifyLocalBackup(dir);
    if (!res.ok) throw new MigrateError("backup", `The backup in ${dir} doesn't check out. ${res.errors.join(" ")}`);
    const { mtd1Inspection, mtd2Inspection, reasons } = res.stockRestoreSuitability;
    if (res.startingState !== "stock-2.6.31" || !mtd1Inspection.validStock || !mtd2Inspection.validStock) {
      throw new MigrateError("not-stock", `Only a hub on stock 2.6.31 can be moved. ${reasons.join(" ")}`);
    }
    if (res.knownHashes.mtd0.status !== "known" || res.knownHashes.mtd3.status !== "known-4.15.600") {
      throw new MigrateError("firmware", "This hub's firmware isn't 4.15.600.");
    }
    return readManifest(dir);
  }

  /**
   * The backup a move with a lost journal takes its settings from: one newer than `original` if they changed before
   * Step 1. 3.0 has a record of it. Anywhere else the user has to say, because a guess could bring back old settings.
   */
  async findDataBackup(original, live) {
    // Beside `original`, and where a new one goes: the user can have named a folder somewhere else.
    const newer = [path.dirname(original.dir), this.backupBaseDir].flatMap((base) =>
      (fs.existsSync(base) ? fs.readdirSync(base) : []).flatMap((name) => {
        try {
          const b = readManifest(path.join(base, name));
          return b.captureVerified && b.createdAt > original.createdAt && b.partitions[6].localSha256 === live.mfg ? [b] : [];
        } catch {
          return []; // not a backup
        }
      }));
    if (live.state === "layout-r") {
      const record = await this.ssh(`cat ${RECORD} 2>/dev/null || true`);
      const source = [original, ...newer].find((b) => record.includes(b.partitions[4].localSha256));
      if (!source) throw new MigrateError("not-confirmed", "This hub runs 3.0, but the backup it was moved with isn't here.");
      return source;
    }
    if (!newer.length) return original;
    const newest = newer.reduce((a, b) => (b.createdAt > a.createdAt ? b : a));
    throw new MigrateError("choose-folder", "There is more than one backup of this hub, and the record of which one this move uses is lost. " +
      `Choose the newest to keep your latest settings: ${newest.dir}`);
  }

  /** Back the hub up into a new folder. A write on the hub meanwhile spoils a backup, so try three times. */
  async capture() {
    this.say("Backing up the hub…");
    for (let attempt = 1; ; attempt++) {
      const res = await backup.captureBackup({ transport: this.transport, baseDir: this.backupBaseDir, busyboxPath: this.busyboxPath });
      if (res.captureVerified === true) return res.backupDir;
      const changed = res.manifest && [...res.manifest.partitions, res.manifest.dataBackup].some((p) => p.changedDuringCapture);
      if (!changed) throw new MigrateError("backup", `The hub couldn't be backed up. ${res.limitations.slice(1).join(" ")}`); // [0]: a live backup is no snapshot
      if (attempt === 3) throw new MigrateError("hub-busy", "The hub was busy while it was backed up. Leave it idle, then try again.");
      this.say("The hub changed while it was backed up. Trying again…");
    }
  }

  /** Lock `dir` and load its journal. A lost one starts again from the backup, and the hub fills in the rest. */
  async openRun(dir, live, isNew = false) {
    const original = this.openBackup(journals.backupDirOf(dir));
    const { release } = this;
    const saved = ({ folder, manifestSha256 }) => ({ folder, manifestSha256 });
    fs.mkdirSync(dir, { recursive: true, mode: 0o700 });
    this.unlock = journals.lockJournal(dir);
    let journal = isNew ? null : journals.readJournal(dir);
    const lost = !isNew && !journal;
    if (!journal) {
      const mfg = fs.readFileSync(path.join(original.dir, "mtd6.bin"));
      journal = journals.newJournal({
        startingState: "stock-2.6.31",
        hub: { mtd6Sha256: sha256(mfg), mac: mfg.toString("hex", 0x1002, 0x1008) },
        originalBackup: saved(original),
        dataBackup: saved(original),
        release: { version: release.version, commit: release.commit, assets: release.assets },
        images: {},
      });
      if (!isNew) for (const step of ["stage-recovery", "stage2"]) journal.steps[step].status = "started"; // they may have run
    }
    this.dir = dir;
    this.journal = journal;
    this.checkHub(live.mfg);
    if (live.state === "stock" && this.status("recovery") !== "pending") {
      throw new MigrateError("restored", "This hub was put back on 2.6.31 since that move. Start a new one.");
    }
    if (live.state === "recovery" && this.status("recovery-key") === "done") {
      throw new MigrateError("in-recovery", "This hub was moved to 3.0 already, but it is in recovery now. Unplug its power, then plug it back in.");
    }
    if (Object.entries(journal.release.assets).some(([name, { sha256: hash }]) => release.assets[name]?.sha256 !== hash)) {
      throw new MigrateError("other-release", `This move was started with Melodious ${journal.release.version}. Continue it with that release's files.`);
    }
    // If this stops, no journal has been saved yet, so the next run asks again.
    if (lost) journal.dataBackup = saved(await this.findDataBackup(original, live));
    const { dataBackup } = journal;
    // Beside `original`, or where capture() put it. It can have the same name there, so go by the manifest.
    const places = [path.dirname(dir), this.backupBaseDir].map((base) => path.join(base, dataBackup.folder));
    const isIt = (place) => {
      try {
        return readManifest(place).manifestSha256 === dataBackup.manifestSha256;
      } catch {
        return false;
      }
    };
    this.data = dataBackup.manifestSha256 === original.manifestSha256 ? original : this.openBackup(places.find(isIt) ?? places[0]);
    if (original.manifestSha256 !== journal.originalBackup.manifestSha256 || this.data.manifestSha256 !== dataBackup.manifestSha256) {
      throw new MigrateError("backup", "The backup isn't the one this move was started with.");
    }
    journal.hub.host = this.host;
    journal.keyPath = this.keyPath;
    journal.userPublicKeyPath = this.userPublicKeyPath;
    journals.saveJournal(dir, journal);
  }

  // ---------------------------------------------------------------- the two images built here

  /** The image in work/ if it is the one that was built from this partition, or a new one. */
  async image(label, file, from, args) {
    const known = this.journal.images[label];
    if (known?.from === from && fs.existsSync(file)) {
      const body = fs.readFileSync(file);
      if (sha256(body) === known.sha256) return asImage(body, SIZES[label]);
    }
    this.say(label === "root" ? "Building this hub's 3.0 system…" : "Moving your settings to the 3.0 layout…");
    await runPython("build", this.pythonPath, [...args, "--out", file]);
    const body = fs.readFileSync(file);
    const report = label === "data" ? JSON.parse(fs.readFileSync(`${file}.report.json`, "utf8")) : null;
    if (sha256(body) !== fs.readFileSync(`${file}.sha256`, "utf8").trim() || body.length > SIZES[label] ||
        (report && (body.length % BLOCK !== 0 || !(report.estimatedFreeKiB >= DATA_FLOOR_KIB)))) {
      throw new MigrateError("build", `${path.basename(file)} wasn't built correctly.`);
    }
    const image = asImage(body, SIZES[label]);
    this.journal.images[label] = { from, size: body.length, sha256: image.sha256, padded: image.padded };
    journals.saveJournal(this.dir, this.journal);
    for (const warning of report?.warnings ?? []) this.say(`Warning: ${warning}`);
    return image;
  }

  async buildImages() {
    const { hubDir, manifestBody } = this.release;
    const { dir, partitions } = this.data;
    const work = path.join(this.dir, "work");
    const pin = path.join(work, "dropbearmulti.pin");
    fs.mkdirSync(work, { recursive: true, mode: 0o700 });
    // The data builder reads these two; the hub zip doesn't carry them.
    fs.writeFileSync(path.join(hubDir, "melodious-update.json"), manifestBody);
    fs.writeFileSync(pin, `SHA256=${hubUpdate.DROPBEAR_SHA256}\nSIZE=${hubUpdate.DROPBEAR_SIZE}\n`);
    this.rootImage = await this.image("root", path.join(work, "slim-root-extra.sqfs"), partitions[3].localSha256,
      [path.join(hubDir, HUB_TOOLS, "build_slim_root.py"), "--mtd3", path.join(dir, "mtd3.bin")]);
    this.dataImage = await this.image("data", path.join(work, "mtd4-layout-r.jffs2"), partitions[4].localSha256,
      [path.join(hubDir, HUB_TOOLS, "build_migrated_mtd4.py"), "--backup", dir, "--payload-dir", hubDir,
        "--dropbear", path.join(this.releaseDir, "dropbearmulti"), "--dropbear-pin", pin]);
  }

  // ---------------------------------------------------------------- files in the hub's RAM

  async hubSha256(file) {
    return /^[0-9a-f]{64}(?= )/.exec(await this.ssh(`${this.sha256sum} ${file}`))?.[0];
  }

  async upload(name, body, mode = "600") {
    const info = await this.ssh("cat /proc/meminfo /proc/mounts");
    const kb = (key) => Number(new RegExp(`^${key}:\\s*(\\d+) kB`, "m").exec(info)?.[1] ?? 0);
    // 2.6.31 has no MemAvailable: count what it can free, as hub_update.sh does.
    const free = (kb("MemAvailable") || kb("MemFree") + kb("Inactive\\(file\\)") + kb("SReclaimable")) * 1024;
    if (free < body.length + hubUpdate.FLASH_STAGE_RAM_MARGIN_BYTES || !/ \/var\/volatile (tmpfs|ramfs) /.test(info)) {
      throw new MigrateError("hub-memory", "The hub doesn't have enough free memory. Restart it, then try again.");
    }
    const file = `${RAM_DIR}/${name}`;
    await this.ssh(`cat > ${file} && chmod ${mode} ${file}`, { input: body, timeoutMs: Math.max(90000, 45000 + body.length / 12) });
    if (await this.hubSha256(file) !== sha256(body)) throw new MigrateError("upload", `${name} didn't reach the hub intact. Try again.`);
  }

  // ---------------------------------------------------------------- Steps 1-3, on 2.6.31

  async checkStock() {
    if (Object.values(this.networkInterfaces()).flat().some((a) => a.family === "IPv4" && a.address.startsWith("192.168.76."))) {
      throw new MigrateError("network", "This computer is already on 192.168.76.x, the network the hub's recovery uses. Disconnect it first.");
    }
    this.say("Checking the hub…");
    const pre = await backup.runPreflight({ transport: this.transport, busyboxPath: this.busyboxPath });
    if (!/^2\.6\.31\b/.test(pre.kernel.osrelease ?? "")) {
      throw new MigrateError("not-stock", "This hub already has a 3.0 test setup. Only a hub on stock 2.6.31 can be moved.");
    }
    if (pre.memory.status === "unsupported") throw new MigrateError("memory", "This hub has 32 MB of memory. 3.0 needs 64 MB.");
    const cache = pre.mounts.find((m) => m.source === "/dev/mtdblock5")?.mountPoint;
    if (!pre.canCapture || !cache) {
      throw new MigrateError("unsupported", `This hub's system won't allow the update. ${[...pre.blockingReasons, ...pre.indeterminateReasons].join(" ")}`.trim());
    }
    if (/^ota=/m.test(await this.ssh(hubUpdate.CACHE_OTA_PROBE))) {
      throw new MigrateError("ota", "A Logitech firmware update or factory reset is waiting on this hub.");
    }

    const pointers = await this.ssh(`cd ${cache}/kernel6/boot 2>/dev/null || exit 0; ` +
      'for p in active previous; do if [ -e $p ] || [ -L $p ]; then echo "$p=$(cat $p 2>/dev/null)"; fi; done');
    const mine = this.journal && this.status("stage-recovery") !== "pending";
    this.staged = mine && pointers.trim() === `active=${this.release.recoveryId}`;
    if (pointers.trim() && !this.staged) throw new MigrateError("boot-pointer", "This hub already has a 3.0 test setup.");
    // Once this move has staged something, only the stager can tell what is in the way and what is its own.
    const free = pre.mountedFreeSpace.mtd5MountedFreeKb;
    if (!mine && !(free >= MIN_STAGE_FREE_KIB)) {
      throw new MigrateError("hub-space", free === null
        ? `The hub's free space can't be read. ${pre.indeterminateReasons.join(" ")}`
        : `There isn't enough free space on the hub: ${free} KiB of the ${MIN_STAGE_FREE_KIB} KiB needed.`);
    }
  }

  async fromStock(live) {
    await this.checkStock();
    if (!this.journal) await this.openRun(journals.migrationDirFor(await this.capture()), live, true);
    try {
      if (await this.writer() === "running") await this.waitForWriter(); // from a run that lost the link
      await this.ssh(`rm -rf ${RAM_DIR} && mkdir ${RAM_DIR} && chmod 700 ${RAM_DIR}`);
      this.sha256sum = `${RAM_DIR}/busybox sha256sum`; // stock BusyBox has none
      await this.upload("busybox", fs.readFileSync(this.busyboxPath), "700");

      // While mtd1 is still stock, settings changed since the backup can be picked up. After that the
      // hub can't be backed up as a stock hub any more.
      const isBackedUp = async (i) => await this.hubSha256(this.data.partitions[i].deviceRead) === this.data.partitions[i].localSha256;
      const loaderStarted = !(await isBackedUp(1));
      await this.buildImages();
      for (let tries = 1; !loaderStarted && !(await isBackedUp(4)); tries++) {
        if (tries === 3) throw new MigrateError("hub-busy", "The hub's settings keep changing. Leave it idle, then try again.");
        this.say("The hub's settings changed since the backup. Taking a new one…");
        this.data = this.openBackup(await this.capture());
        this.journal.dataBackup = { folder: this.data.folder, manifestSha256: this.data.manifestSha256 };
        await this.buildImages();
      }

      // Both run again on every visit to 2.6.31. The loader can only start what is staged on mtd5, and
      // stock clears that partition when it updates itself.
      await this.stageRecovery();
      await this.writeLoader(loaderStarted);
    } catch (err) {
      await this.ssh(`pidof mtdflash >/dev/null || rm -rf ${RAM_DIR}`).catch(() => {});
      throw err;
    }

    this.mark("reboot", "started");
    await this.ssh("sync; reboot").catch(() => {}); // the link can drop before ssh answers
    this.checkHub(await this.recovery.hash("mfg"));
  }

  async stageRecovery() {
    const { recovery, recoverySums, recoveryId, tools } = this.release;
    this.mark("stage-recovery", "started");
    await this.ssh(`mkdir ${RAM_DIR}/${recoveryId}`);
    await this.upload("k6-stage-recovery", tools.get("k6-stage-recovery"), "700");
    await this.upload(`${recoveryId}/kernel.uImage`, recovery.body);
    await this.upload(`${recoveryId}/SHA256SUMS`, recoverySums);
    const out = await this.ssh(`${RAM_DIR}/k6-stage-recovery ${this.staged ? "--replace-active " : ""}${RAM_DIR}/${recoveryId}`,
      { timeoutMs: this.t.writeMs });
    if (!out.includes(`${recoveryId} staged and active`)) throw new MigrateError("stage", `Recovery wasn't staged: ${out.trim()}`);
    await this.ssh(`rm -rf ${RAM_DIR}/k6-stage-recovery ${RAM_DIR}/${recoveryId}`);
    this.mark("stage-recovery", "done", { id: recoveryId });
  }

  /** mtdflash's exit code, "running", or "" when it stopped without one. */
  async writer() {
    return (await this.ssh(`p=$(pidof mtdflash); cat ${WRITER_RC} 2>/dev/null || echo "\${p:+running}"`)).trim();
  }

  async writeLoader(loaderStarted) {
    const image = `${RAM_DIR}/harmony-hub-loader.uImage`;
    this.mark("loader", "started");
    await this.upload("mtdflash", this.release.tools.get("mtdflash"), "700");
    await this.upload("harmony-hub-loader.uImage", this.release.stockLoader.body);
    const verified = async () => /^rc=0$/m.test(await this.ssh(`${RAM_DIR}/mtdflash verify kernel ${image} >/dev/null 2>&1; echo rc=$?`));
    let written = loaderStarted && await verified();
    for (let attempt = 1; !written; attempt++) {
      if (attempt === 3) {
        const log = await this.ssh(`cat ${WRITER_LOG}`).catch(() => "");
        throw new MigrateError("loader", `Writing the loader failed. The hub still starts its old system. ${log.trim().split("\n").pop()}`);
      }
      if (attempt > 1) this.say("Writing failed. Trying again…");
      // mtdflash prints as it goes, so a dropped link would kill it partway: detach it, then poll.
      await this.ssh(`rm -f ${WRITER_RC}; sh -c "trap '' HUP; ${RAM_DIR}/mtdflash write kernel ${image} >${WRITER_LOG} 2>&1; ` +
        `echo \\$? >${WRITER_RC}" </dev/null >/dev/null 2>&1 &`).catch(() => {}); // it may have started all the same
      written = await this.waitForWriter() === "0" && await verified();
    }
    this.mark("loader", "done", { sha256: this.release.stockLoader.sha256 });
  }

  /** Like writer(), once it has ended. */
  async waitForWriter() {
    const until = Date.now() + this.t.writeMs;
    for (let gone = 0; gone < 2;) {
      await sleep(this.t.pollMs);
      if (Date.now() > until) throw new MigrateError("loader", "Lost contact with the hub while it was writing. Leave it plugged in, then try again.");
      const state = await this.writer().catch(() => "running"); // the write goes on without the link
      if (/^\d+$/.test(state)) return state;
      gone = state === "running" ? 0 : gone + 1;
    }
    return "";
  }

  // ---------------------------------------------------------------- Steps 4-9, in recovery

  /**
   * Send writes in order. A failed or unanswered one may have stopped partway, so the list starts again,
   * once; a raw partition that already holds its image is skipped.
   */
  async write(writes) {
    for (let attempt = 1; ; attempt++) {
      try {
        for (const { step, partition, target, file, expect, guard } of writes) {
          if (!partition || await this.recovery.hash(partition) !== file.padded) {
            await guard?.();
            this.checkHub(await this.recovery.hash("mfg")); // the cable can be in another hub by now
            this.mark(step, "started");
            await this.recovery.post(target, file, expect);
          } else if (this.status(step) === "done") continue;
          this.mark(step, "done", { sha256: file?.sha256, id: expect.id });
        }
        return;
      } catch (err) {
        if (!err.retry || attempt === 2) throw err;
        journals.logEvent(this.dir, err.message);
        this.say("Writing failed. Trying again…");
      }
    }
  }

  writeRaw(step, partition, file, guard) {
    return this.write([{ step, partition, target: `/flash/${partition}`, file, expect: { partition, sha256: file.sha256 }, guard }]);
  }

  writeStore() {
    const { core, dongle, stage2, stage2Id } = this.release;
    const pack = (name, file) => ({ step: name, target: `/flash/${name}`, file, expect: { partition: name, sha256: file.sha256 } });
    return this.write([
      { step: "store", target: "/flash/store?erase=1", expect: { partition: "store", action: "erased" } },
      pack("core", core),
      pack("dongle", dongle),
      // Last: recovery writes the boot pointer at the end of this one, and until then the hub starts recovery.
      { step: "stage2", target: "/flash/stage2", file: stage2, expect: { partition: "stage2", sha256: stage2.sha256, id: stage2Id } },
    ]);
  }

  async fromRecovery() {
    const { recovery, loader, stockLoader } = this.release;
    for (const step of ["stage-recovery", "loader", "reboot"]) if (this.status(step) !== "done") this.mark(step, "done");
    if (this.status("final-boot") === "pending") { // after its first start 3.0 changes data, which is then not to be replaced
      await this.buildImages();
      await this.writeRaw("recovery", "recovery", recovery, async () => {
        // Once loader-r has been started, mtd2 is all the hub can start from. Never write it again. The hub is
        // asked too, because a journal can be lost or out of date.
        if (this.status("loader-r") !== "pending" || await this.recovery.hash("loader") !== stockLoader.padded) {
          throw new MigrateError("recovery-mismatch", "The hub's recovery isn't the one from this release, and it can't be replaced safely now. Leave the hub powered.");
        }
      });
      await this.writeRaw("loader-r", "loader", loader);
      await this.writeRaw("root", "root", this.rootImage);
      await this.writeRaw("data", "data", this.dataImage);
    }
    if (["store", "core", "dongle", "stage2"].some((step) => this.status(step) !== "done")) await this.writeStore();

    // If 3.0 falls back to recovery: restart once more, then rewrite the store once, then stop.
    for (const retry of this.status("final-boot") === "pending" ? ["", "restart", "store"] : ["restart", "store"]) {
      if (retry === "store") await this.writeStore();
      this.mark("final-boot", "started");
      await this.recovery.post("/reboot", null, { action: "rebooting" }).catch((err) => { if (!err.retry) throw err; });
      await sleep(this.t.rebootMs);
      const live = await this.waitForHub(this.t.bootMs);
      if (live.state === "none") {
        throw new MigrateError("offline", `The hub restarted but isn't answering at ${this.host}. Find its address on your network, then try again. ${live.error.message}`);
      }
      this.checkHub(live.mfg);
      if (live.state === "layout-r") return;
    }
    throw new MigrateError("final-boot", "3.0 did not start. The hub is still in recovery, so nothing is lost.");
  }

  // ---------------------------------------------------------------- Step 9, on 3.0

  async finish() {
    if (!this.journal.images.root) await this.buildImages(); // the journal was lost
    const out = await this.ssh(`sha256sum /dev/mtd1ro /dev/mtd2ro /dev/mtd3ro ; cat ${RECORD} 2>/dev/null || true`);
    const hashes = [...out.matchAll(/^([0-9a-f]{64}) /gm)].map((m) => m[1]);
    const { loader, recovery, tools, hubDir } = this.release;
    if (String(hashes) !== String([loader.padded, recovery.padded, this.journal.images.root.padded]) ||
        !out.includes(`"sourceMtd4Sha256": "${this.data.partitions[4].localSha256}"`)) {
      throw new MigrateError("not-confirmed", "This hub runs 3.0, but not the one this move installed.");
    }
    for (const step of journals.STEPS.slice(0, -1)) if (this.status(step) !== "done") this.mark(step, "done");

    this.mark("recovery-key", "started");
    this.sha256sum = "sha256sum";
    try {
      await this.ssh(`rm -rf ${RAM_DIR} && mkdir ${RAM_DIR} && chmod 700 ${RAM_DIR}`);
      await this.upload("k6-stage", tools.get("k6-stage"), "700");
      await this.upload("stage-recovery-key.sh", fs.readFileSync(path.join(hubDir, HUB_TOOLS, "stage-recovery-key.sh")));
      await this.upload("owner.pub", this.publicKey);
      for (const until = Date.now() + this.t.storeBusyMs; ; await sleep(this.t.storePollMs)) {
        try {
          await this.ssh(`${RAM_DIR}/k6-stage ${RAM_DIR}/stage-recovery-key.sh ${RAM_DIR}/owner.pub`);
          break;
        } catch (err) { // only these two pass on their own
          if (Date.now() >= until || !/the store mount is not writable|another staging operation is running/.test(err.message)) throw err;
        }
      }
      await this.ssh(`rm -rf ${RAM_DIR}`);
    } catch (err) {
      throw new MigrateError("recovery-key", `The hub works. One step is left: saving your SSH key for recovery. ${err.message}`);
    }
    this.mark("recovery-key", "done");
  }

  async run() {
    try {
      this.publicKey = readPublicKey(this.userPublicKeyPath);
      this.say("Checking the release…");
      this.release = await checkRelease(this.releaseDir, this.pythonPath);
      this.busyboxPath = path.join(this.release.hubDir, "third_party/busybox-1.37.0/busybox");

      const live = await this.waitForHub((this.dir || this.unfinished({}).length) ? this.t.bootMs : 0);
      if (live.state === "none") {
        throw new MigrateError("offline", `The hub isn't answering. Check its power, and the USB cable if it is in recovery. ${live.error.message}`);
      }
      const found = this.dir ? [this.dir] : this.unfinished(live);
      if (!found.length && live.state === "layout-r") throw new MigrateError("already-moved", "This hub already runs 3.0.");
      if (found.length > 1 || (!found.length && live.state === "recovery")) {
        throw new MigrateError("choose-folder", "This hub's move was started already. Choose the backup folder it was started with.");
      }
      if (found.length) await this.openRun(found[0], live);
      if (!this.journal || this.status("recovery-key") !== "done") {
        if (live.state === "stock") await this.fromStock(live);
        if (live.state !== "layout-r") await this.fromRecovery().catch((err) => { if (err.code !== "layout-r") throw err; });
        await this.finish();
      }
      return { backupDir: journals.backupDirOf(this.dir), migrationDir: this.dir };
    } catch (err) {
      if (this.journal) journals.logEvent(this.dir, `stopped: ${err.message}`);
      throw err;
    } finally {
      this.unlock();
    }
  }
}

/**
 * Move a stock 2.6.31 hub to 3.0, or continue a move that was interrupted.
 *
 * releaseDir holds the release's files, SHA256SUMS.txt, melodious-update.json and
 * the unpacked hub zip. onStep gets { step, status } as each of the journal's steps
 * starts and ends, and { text } in between. Resolves to { backupDir, migrationDir }
 * once the hub runs 3.0 and has the owner's recovery key. Calling it again after an
 * error continues from there; migrationDir names the folder when there are several.
 */
async function migrateHub(options) {
  return new Migration(options).run();
}

module.exports = { MigrateError, migrateHub };
