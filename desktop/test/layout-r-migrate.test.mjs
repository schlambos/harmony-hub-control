import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import crypto from "node:crypto";
import { once } from "node:events";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test, { after, before } from "node:test";
import zlib from "node:zlib";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const backup = require("../src/layout-r-backup.js");
const hubUpdate = require("../src/hub-update.js");
const { STEPS } = require("../src/layout-r-journal.js");
const { MigrateError, migrateHub } = require("../src/layout-r-migrate.js");
const { resolvePythonExecutable } = require("../src/wizard/bridge.js");

const win = process.platform === "win32";
const python = resolvePythonExecutable({ isPackaged: false });
const sha256 = (data) => crypto.createHash("sha256").update(data).digest("hex");
const pad = (body, size) => Buffer.concat([body, Buffer.alloc(size - body.length, 0xff)]);
const RAM = "/var/volatile/k6mig";
const remove = (dir) => fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });

// ---------------------------------------------------------------- made-up images and a release

function uimage(name, payload, load = 0x80060000) {
  const head = Buffer.alloc(64);
  head.writeUInt32BE(0x27051956, 0);
  head.writeUInt32BE(payload.length, 12);
  head.writeUInt32BE(load, 16);
  head.writeUInt32BE(load, 20);
  head.writeUInt32BE(zlib.crc32(payload), 24);
  head.set([5, 5, 2, 3], 28); // Linux, MIPS, kernel, LZMA
  head.write(name, 32, "latin1");
  head.writeUInt32BE(zlib.crc32(head), 4);
  return Buffer.concat([head, payload]);
}

/** A ustar archive; a null body makes a folder. */
function tar(entries) {
  const blocks = entries.flatMap(([name, body]) => {
    const head = Buffer.alloc(512);
    head.write(name, 0);
    head.write("0000644\0" + "0000000\0".repeat(2), 100);
    head.write(`${(body?.length ?? 0).toString(8).padStart(11, "0")}\0${"0".repeat(11)}\0        ${body ? "0" : "5"}`, 124);
    head.write("ustar\u000000", 257);
    head.write(`${head.reduce((sum, b) => sum + b, 0).toString(8).padStart(6, "0")}\0 `, 148);
    return [head, body ?? Buffer.alloc(0), Buffer.alloc((512 - ((body?.length ?? 0) % 512)) % 512)];
  });
  return Buffer.concat([...blocks, Buffer.alloc(1024)]);
}

/** The seven partitions of a stock hub, good enough for the backup module's own checks. */
function makeStock(serial = 1) {
  const lzma = Buffer.alloc(512, 0x5a);
  lzma[0] = 0x5d;
  lzma.writeUInt32LE(4096, 1);
  lzma.writeBigUInt64LE(1048576n, 5);
  const kernel = pad(uimage("Pimento Kernel Image", lzma, 0x80002000), 0xf0000);
  const root = Buffer.alloc(0x400000, 0xff).fill(0, 0, 4096);
  root.write("hsqs");
  root.writeUInt16LE(2, 20);
  root.writeUInt16LE(4, 28);
  root.writeBigUInt64LE(1200n, 40);
  const jffs2 = (seed) => pad(Buffer.from([0x19, 0x85, seed]), 0x500000);
  const mfg = Buffer.alloc(0x10000, 0x55);
  mfg.set([0xc8, 0xdb, 0x26, 0, 0, serial], 0x1002);
  return [Buffer.alloc(0x10000, 0xaa), kernel, kernel, root, jffs2(1), jffs2(2), mfg];
}

// Stand-ins for the two builders: the same command lines, checks and outputs, on made-up images.
const BUILD_ROOT = `
import hashlib, json, sys
a = dict(zip(sys.argv[1::2], sys.argv[2::2]))
image = b'hsqs' + hashlib.sha256(open(a['--mtd3'], 'rb').read()).digest() * 5000
open(a['--out'], 'wb').write(image)
open(a['--out'] + '.sha256', 'w').write(hashlib.sha256(image).hexdigest() + '\\n')
json.dump([sys.argv[1:], sys.flags.isolated, sys.flags.dont_write_bytecode], open(a['--out'] + '.argv', 'w'))
`;
const BUILD_DATA = `
import hashlib, json, os, sys
a = dict(zip(sys.argv[1::2], sys.argv[2::2]))
json.load(open(os.path.join(a['--payload-dir'], 'melodious-update.json')))
sha = hashlib.sha256(open(os.path.join(a['--backup'], 'mtd4.bin'), 'rb').read()).hexdigest()
free = int(os.environ.get('FAKE_FREE_KIB', '2227'))
if free < 1536:
    print('error: estimated free space %d KiB is below the 1536 KiB Layout R mtd4 floor' % free, file=sys.stderr)
    sys.exit(1)
image = (b'\\x19\\x85' + sha.encode()).ljust(int(os.environ.get('FAKE_BLOCKS', '2')) * 65536, b'\\xff')
open(a['--out'], 'wb').write(image)
open(a['--out'] + '.sha256', 'w').write(hashlib.sha256(image).hexdigest() + '\\n')
json.dump({'estimatedFreeKiB': free, 'warnings': os.environ.get('FAKE_WARNINGS', '').splitlines()}, open(a['--out'] + '.report.json', 'w'))
json.dump([sys.argv[1:], open(a['--dropbear-pin']).read()], open(a['--out'] + '.argv', 'w'))
`;

let release; // { dir, files, stage2Id, recoveryId }
let scratch;

/** Write release files with their checksums, and the unpacked hub zip. */
function writeRelease(dir, files) {
  const hubDir = path.join(dir, "melodious-hub-3.0.0");
  const put = (name, body) => {
    fs.mkdirSync(path.dirname(path.join(hubDir, name)), { recursive: true });
    fs.writeFileSync(path.join(hubDir, name), body);
  };
  put("third_party/busybox-1.37.0/busybox", "BusyBox 1.37\n");
  put("build/kernel6-sprint1/tools/build_slim_root.py", BUILD_ROOT);
  put("build/kernel6-sprint1/tools/build_migrated_mtd4.py", BUILD_DATA);
  put("build/kernel6-sprint1/tools/stage-recovery-key.sh", "#!/bin/sh\n");
  execFileSync(python, ["-m", "zipfile", "-c", path.join(dir, "melodious-hub-3.0.0.zip"), hubDir]);
  for (const [name, body] of Object.entries(files)) fs.writeFileSync(path.join(dir, name), body);
  const names = fs.readdirSync(dir).filter((n) => fs.statSync(path.join(dir, n)).isFile());
  fs.writeFileSync(path.join(dir, "SHA256SUMS.txt"), names.map((n) => `${sha256(fs.readFileSync(path.join(dir, n)))}  ${n}\n`).join(""));
}

const bundleId = (kernel) => sha256(`${sha256(kernel)}  kernel.uImage\n`);

function stage2Tar(name, ...packs) {
  const lzma = execFileSync(python, ["-c",
    "import lzma, sys; sys.stdout.buffer.write(lzma.compress(sys.stdin.buffer.read(), format=lzma.FORMAT_ALONE))"],
  { input: `vmlinux ${packs.map(sha256).join(" ")} end` });
  const kernel = uimage(name, lzma);
  const id = bundleId(kernel);
  return { id, body: tar([[`${id}/`, null], [`${id}/SHA256SUMS`, Buffer.from(`${sha256(kernel)}  kernel.uImage\n`)], [`${id}/kernel.uImage`, kernel]]) };
}

before(() => {
  scratch = fs.mkdtempSync(path.join(os.tmpdir(), "layout-r-migrate-"));
  fs.writeFileSync(path.join(scratch, "key"), "-----BEGIN OPENSSH PRIVATE KEY-----\nprivate-bytes\n");
  fs.writeFileSync(path.join(scratch, "key.pub"), "ssh-ed25519 AAAAC3public-bytes owner\n");
  const core = Buffer.concat([Buffer.from("hsqs"), crypto.randomBytes(5000)]);
  const dongle = Buffer.concat([Buffer.from("hsqs"), crypto.randomBytes(3000)]);
  const stage2 = stage2Tar("Linux-6.18.65-k6s2-r", core, dongle);
  const files = {
    "melodious-update.json": JSON.stringify({ version: "3.0.0", commit: "0123abc" }),
    "harmony-hub-loader.uImage": uimage("Linux-6.18.65-loader", crypto.randomBytes(90000)),
    "harmony-hub-loader-layout-r.uImage": uimage("Linux-6.18.65-loader-r", crypto.randomBytes(90000)),
    "harmony-hub-recovery.uImage": uimage("Linux-6.18.65-recovery", crypto.randomBytes(1100000)),
    "k6s2-core.sqfs": core,
    "k6s2-dongle.sqfs": dongle,
    "k6s2-layout-r-stage2.tar": stage2.body,
    "k6s2-staging-tools.tar": tar(["SHA256SUMS", "k6-stage", "k6-stage-recovery", "mtdflash"].map((n) => [n, Buffer.from(`${n}\n`)])),
    dropbearmulti: Buffer.from("dropbear"),
  };
  const dir = path.join(scratch, "release");
  fs.mkdirSync(dir);
  writeRelease(dir, files);
  release = { dir, files, stage2Id: stage2.id, recoveryId: bundleId(files["harmony-hub-recovery.uImage"]) };
});
after(() => remove(scratch));

// ---------------------------------------------------------------- a hub

const STOCK_MAP = backup.STOCK_PARTITIONS;
const LAYOUT_R_MAP = [
  ["u-boot", 0x000000, 0x010000], ["loader", 0x010000, 0x0f0000], ["recovery", 0x100000, 0x1b0000], ["root", 0x2b0000, 0x310000],
  ["data", 0x5c0000, 0x590000], ["store", 0xb50000, 0x4a0000], ["mfg", 0xff0000, 0x010000],
].map(([name, offset, size]) => ({ name, offset, size }));

/**
 * One 16 MiB flash seen through whichever partition map the running system has, so a Layout R write
 * really lands on the stock partitions under it. Files on mtd5 are kept beside it, and are gone once
 * their part of the flash is written. SSH answers on 2.6.31 and on 3.0, HTTP in recovery.
 */
class FakeHub {
  constructor(stock = makeStock()) {
    Object.assign(this, {
      stock, flash: Buffer.concat(stock), cache: {}, store: null, ram: new Map(), writer: null,
      log: [], commands: [], posts: [], faults: [], uploads: [],
      kernel: "2.6.31-g89d565c", memTotal: 62524, memFree: 25592, cacheFree: 4340, flags: "0xc00", ota: "",
      fallBacks: 0, busy: 0, unplugged: false, tar: tar([["./", null], ["./codex/a", Buffer.from("a")]]), onHash: () => {},
      polls: 0, digestTime: () => 120 * (++this.polls >> 1), // DailyDigest.json's: rewritten every other time it is asked
    });
    this.mode = this.boots();
  }

  clone() {
    const { flash, cache, store, ram, stock } = this;
    return Object.assign(new FakeHub(stock), { flash: Buffer.from(flash), cache: { ...cache }, store: store && { ...store }, ram: new Map(ram), mode: this.mode });
  }

  get map() { return this.mode === "stock" ? STOCK_MAP : LAYOUT_R_MAP; }

  part(i) {
    const { offset, size } = this.map[i];
    return this.flash.subarray(offset, offset + size);
  }

  /** What U-Boot, then the loader it finds, start from this flash. */
  boots() {
    const image = (at) => (this.flash.readUInt32BE(at) === 0x27051956 ? this.flash.toString("latin1", at + 32, at + 64).replace(/\0.*$/s, "") : "");
    const name = image(0x010000) || image(0x100000);
    if (name.endsWith("-recovery")) return "recovery";
    if (name.endsWith("-loader")) return this.cache?.active === release.recoveryId ? "recovery" : "dead"; // it has no fallback
    if (name.endsWith("-loader-r")) {
      const { active, core } = this.store ?? {};
      const works = active === release.stage2Id && core === sha256(release.files["k6s2-core.sqfs"]) &&
        this.flash.toString("latin1", 0x2b0000, 0x2b0004) === "hsqs" && this.flash.readUInt16BE(0x5c0000) === 0x1985;
      if (works && this.fallBacks-- <= 0) return "layout-r";
      return image(0x100000).endsWith("-recovery") ? "recovery" : "dead";
    }
    return name && this.flash.subarray(0x1f0000, 0x5f0000).equals(this.stock[3]) ? "stock" : "dead";
  }

  restart() {
    this.ram.clear();
    this.writer = null;
    this.mode = this.boots();
    if (this.mode === "layout-r") this.part(4)[0x40000] = 0x42; // 3.0 writes to its data from the first start
  }

  /** mtdflash: block 0 is erased first and written last. */
  writeRaw(i, body, half = false) {
    const part = this.part(i);
    const image = pad(body, part.length);
    part.fill(0xff, 0, 0x10000);
    image.copy(part, 0x10000, 0x10000, half ? Math.max(0x20000, part.length >> 1) : part.length);
    if (!half) image.copy(part, 0, 0, 0x10000);
    if (this.map === LAYOUT_R_MAP && i >= 4) this.cache = null; // both lie on the old mtd5
  }

  takeFault(target) {
    const at = this.faults.findIndex((f) => f.target === target);
    return at < 0 ? {} : this.faults.splice(at, 1)[0];
  }

  // -------------------------------------------------------------- SSH

  read(file) {
    const dev = /^\/dev\/mtd(\d)(?:ro)?$/.exec(file);
    const body = dev ? this.part(Number(dev[1])) : this.ram.get(file);
    if (!body) throw new Error(`cat: can't open '${file}': No such file or directory`);
    return body;
  }

  hash(files) {
    return files.split(" ").map((f) => {
      this.onHash(f);
      return `${sha256(this.read(f))}  ${f}\n`;
    }).join("");
  }

  async ssh(command, { input } = {}) {
    this.commands.push(command);
    if (this.unplugged || !["stock", "layout-r"].includes(this.mode)) throw new Error("ssh: connect to host hub port 22: Connection refused");
    const noWriter = () => assert.ok(!(this.writer?.polls > 0), "mtdflash is still running");
    const drop = (prefix) => { for (const f of this.ram.keys()) if (f.startsWith(prefix)) this.ram.delete(f); return ""; };
    const mounts = "/dev/mtdblock5 /cache jffs2 rw 0 0\ntmpfs /var/volatile tmpfs rw,relatime 0 0\n";
    const rules = [
      [/^cat \/proc\/sys\/kernel\/osrelease \/proc\/mtd$/, () => {
        const parts = this.map.map(({ name, size }, i) => `mtd${i}: ${size.toString(16).padStart(8, "0")} 00010000 "${name}"\n`);
        return `${this.mode === "stock" ? this.kernel : "6.18.65-harmony-k6s2"}\ndev:    size   erasesize  name\n${parts.join("")}`;
      }],
      [/^cat \/proc\/meminfo \/proc\/mounts$/, () => `MemTotal: ${this.memTotal} kB\nMemFree: ${this.memFree} kB\nInactive(file): 100 kB\n${mounts}`],
      [/^cat > (\S+) && chmod \d+ \1$/, (m) => { this.ram.set(m[1], Buffer.from(input)); this.uploads.push(m[1]); return ""; }],
      [/^(\S+\/busybox) sha256sum (\S+)$/, (m) => this.read(m[1]) && this.hash(m[2])],
      [/^sha256sum (\/\S+(?: \/\S+)*?)( ; cat \S+ 2>\/dev\/null \|\| true)?$/, (m) => {
        if (this.mode === "stock") throw new Error("sh: sha256sum: not found");
        const record = { schemaVersion: 1, sourceMtd4Sha256: this.part(4).toString("latin1", 2, 66) };
        return this.hash(m[1]) + (m[2] ? JSON.stringify(record, null, 2) : "");
      }],
      [/^cat \/data\/codex\/layout-r-migration\.json 2>\/dev\/null \|\| true$/, () =>
        (this.mode === "stock" ? "" : JSON.stringify({ sourceMtd4Sha256: this.part(4).toString("latin1", 2, 66) }, null, 2))],
      [/^rm -rf (\S+) && mkdir \1 && chmod 700 \1$/, (m) => { noWriter(); return drop(m[1]); }],
      [/^(?:pidof mtdflash >\/dev\/null \|\| )?rm -rf (\S+)(?: (\S+))?$/, (m) => { if (m[2]) drop(m[2]); return drop(m[1]); }],
      [/^mkdir \/var\/volatile\/k6mig\/[0-9a-f]{64}$/, () => ""],
      [/^cd \/cache\/kernel6\/boot 2>\/dev\/null \|\| exit 0; for p in active previous; do /, () =>
        ["active", "previous"].filter((p) => this.cache[p] !== undefined).map((p) => `${p}=${this.cache[p]}\n`).join("")],
      [/^(\S+)\/k6-stage-recovery (--replace-active )?\1\/([0-9a-f]{64})$/, (m) => {
        const [, dir, replace, id] = m;
        this.log.push("stage recovery");
        assert.equal(sha256(this.read(`${dir}/${id}/SHA256SUMS`)), id);
        assert.ok(String(this.read(`${dir}/${id}/SHA256SUMS`)).startsWith(sha256(this.read(`${dir}/${id}/kernel.uImage`))));
        if (this.cache.active && this.cache.active !== id && !replace) throw new Error("Recovery staging stopped: another stage-2 is active on mtd5");
        this.cache.active = id;
        return `Recovery image ${id} staged and active; mtd5 has 2731 KiB free\n`;
      }],
      [/^rm -f (\S+); sh -c "trap '' HUP; (\S+)\/mtdflash write kernel (\S+) >(\S+) 2>&1; echo \\\$\? >\1" <\/dev\/null >\/dev\/null 2>&1 &$/, (m) => {
        this.log.push("write mtd1");
        noWriter();
        this.read(`${m[2]}/mtdflash`);
        const fault = this.takeFault("mtdflash");
        this.writeRaw(1, this.read(m[3]), Boolean(fault.half));
        this.writer = { polls: 2, rc: fault.half ? fault.rc ?? "" : "0" };
        this.ram.set(m[4], Buffer.from(fault.half ? "mtdflash: read-back mismatch after write\n" : "ok\n"));
        if (fault.powerCut) this.restart();
        return "";
      }],
      [/^p=\$\(pidof mtdflash\); cat \S+ 2>\/dev\/null \|\| echo "\$\{p:\+running\}"$/, () =>
        `${this.writer && this.writer.polls-- > 0 ? "running" : this.writer?.rc ?? ""}\n`],
      [/^(\S+)\/mtdflash verify kernel (\S+) >\/dev\/null 2>&1; echo rc=\$\?$/, (m) => {
        this.log.push("verify mtd1");
        return `rc=${this.read(`${m[1]}/mtdflash`) && this.part(1).equals(pad(this.read(m[2]), 0xf0000)) ? 0 : 1}\n`;
      }],
      [/^cat \S+\/mtdflash\.log$/, () => String(this.read(command.slice(4)))],
      [/^sync; reboot$/, () => { this.log.push("restart"); this.restart(); return ""; }],
      [/^(\S+)\/k6-stage \1\/stage-recovery-key\.sh \1\/owner\.pub$/, (m) => {
        this.log.push("recovery key");
        for (const f of ["k6-stage", "stage-recovery-key.sh"]) this.read(`${m[1]}/${f}`);
        const { error } = this.takeFault("recovery key");
        if (error) throw new Error(error);
        if (this.keyFails) throw new Error("Recovery key provisioning stopped: cannot mount the store");
        this.store.key = String(this.read(`${m[1]}/owner.pub`));
        return "Recovery authorized_keys provisioned\n";
      }],
    ];
    if (command === hubUpdate.CACHE_OTA_PROBE) return this.ota;
    for (const [pattern, answer] of rules) {
      const m = pattern.exec(command);
      if (m) return answer(m);
    }
    throw new Error(`the fake hub doesn't know: ${command}`);
  }

  // The backup module's side. Its own tests cover what it does with a hub's tools; this hub has none, so
  // everything needs the BusyBox it is given.
  async exec(command, { input } = {}) {
    if (this.unplugged || !["stock", "layout-r"].includes(this.mode)) throw new Error("ssh: Connection refused");
    const text = (stdout, stderr = "") => ({ stdout: Buffer.from(stdout), stderr });
    if (command === "cat /dev/mtd6ro 2>/dev/null || cat /dev/mtd6") return { stdout: this.part(6), stderr: "" };
    if (command.startsWith("cat > /var/volatile/busybox-")) {
      assert.equal(String(input), "BusyBox 1.37\n");
      return text("");
    }
    if (command.startsWith("rm -f /var/volatile/busybox-")) return text("");
    if (command.startsWith('echo "@@OSRELEASE@@"')) {
      const given = command.includes("'/var/volatile/busybox-");
      const each = (value) => [0, 1, 2, 3, 4, 5, 6].map((i) => `mtd${i}=${value(i)}`);
      return text([
        "@@OSRELEASE@@", this.kernel, "@@MEMINFO@@", `MemTotal: ${this.memTotal} kB`, `MemFree: ${this.memFree} kB`,
        "@@MTD@@", (await this.ssh("cat /proc/sys/kernel/osrelease /proc/mtd")).split("\n").slice(1).join("\n"),
        "@@MOUNTS@@", "/dev/mtdblock5 /cache jffs2 rw 0 0", "tmpfs /var/volatile tmpfs rw 0 0",
        "@@FLAGS@@", ...each(() => this.flags), "@@DEVICES@@", ...each((i) => `/dev/mtd${i}ro`),
        "@@TOOLS@@", given ? "BUSYBOX" : "",
        "@@DF@@", given ? `/dev/mtdblock5 5120 780 ${this.cacheFree} 15% /cache` : "",
        "@@CAP_SHA256@@", given ? `${sha256("")}  -` : "UNAVAILABLE", "@@CAP_MD5@@", "UNAVAILABLE",
        "@@CAP_TAR@@", given ? "AVAILABLE" : "UNAVAILABLE", "",
      ].join("\n"));
    }
    if (command.startsWith("{ '/var/volatile/busybox-")) return text(`${sha256(this.tar)}  -\n`, "@@TAR_EXIT=0@@\n");
    const m = /^'\/var\/volatile\/busybox-\w+' sha256sum (\S+)$/.exec(command);
    if (m) return text(this.hash(m[1]));
    if (/^'\/var\/volatile\/busybox-\w+' stat -c %Y \/data\/dailydigest\/DailyDigest\.json$/.test(command)) return text(`${this.digestTime()}\n`);
    throw new Error(`the fake hub doesn't know: ${command}`);
  }

  async streamToFile(command, file) {
    const body = command.startsWith("cat ") ? this.read(command.slice(4)) : this.tar;
    fs.writeFileSync(file, body, { flag: "wx" });
    return { bytes: body.length, sha256: sha256(body), md5: crypto.createHash("md5").update(body).digest("hex"), stderr: "" };
  }

  // -------------------------------------------------------------- recovery's HTTP API, as recovery-api.c answers

  async http(req, res) {
    const { socket } = req;
    if (this.mode !== "recovery" || this.unplugged) return void socket.destroy();
    const reply = (status, json) => {
      res.writeHead(status, { "Content-Type": "application/json", Connection: "close" });
      res.end(typeof json === "string" ? json : `${JSON.stringify(json)}\n`);
    };
    const url = new URL(req.url, "http://hub");
    if (req.method === "GET") {
      const label = url.searchParams.get("sha256");
      const i = LAYOUT_R_MAP.findIndex((p) => p.name === label);
      const busy = this.busy-- > 0;
      if (label && i < 0) return reply(404, { ok: false, error: "target MTD partition not found" });
      if (label && busy) return reply(409, { ok: false, error: "another flash operation is already in progress" });
      return reply(200, { ok: true, mode: "recovery", layout: "layout-r", busy, ...(label && { sha256: sha256(this.part(i)), sha256_label: label }) });
    }

    const target = req.url;
    const fault = this.takeFault(target);
    this.log.push(target);
    this.posts.push({ target, headers: req.headers });
    if (fault.hang) return; // reads nothing more and never answers
    if (fault.status === 409) return reply(409, { ok: false, error: "another flash operation is already in progress" });
    const chunks = [];
    for await (const chunk of req) {
      chunks.push(chunk);
      if (fault.cut === "upload") break;
    }
    const body = Buffer.concat(chunks);
    const json = fault.cut === "upload" ? null : this.flashWrite(url, body, req.headers["x-sha256"], Boolean(fault.half));
    if (fault.powerCut) {
      this.restart();
      this.unplugged = true;
      if (fault.backAfter) setTimeout(() => { this.unplugged = false; }, fault.backAfter);
    }
    if (fault.slow) await new Promise((r) => setTimeout(r, fault.slow));
    if (fault.silent) return; // nothing tells the PC
    if (fault.cut) return void socket.destroy();
    if (fault.status) return reply(fault.status, { ok: false, error: fault.error });
    reply(json.error ? 400 : 200, fault.json ?? json);
    if (json.action === "rebooting") this.restart();
  }

  flashWrite(url, body, hash, half) {
    const name = url.pathname.split("/").pop();
    const refuse = (error) => ({ ok: false, error });
    if (name === "reboot") return { ok: true, action: "rebooting" };
    const i = LAYOUT_R_MAP.findIndex((p) => p.name === name);
    if (name === "store" && url.search === "?erase=1") {
      this.writeRaw(i, Buffer.alloc(0));
      this.store = half ? null : {};
      return { ok: true, partition: "store", action: "erased" };
    }
    if (sha256(body) !== hash) return refuse("SHA-256 mismatch");
    if (name === "stage2") {
      const kernel = body.subarray(body.indexOf(Buffer.from([0x27, 0x05, 0x19, 0x56])));
      if (!kernel.toString("latin1", 32, 64).includes("k6s2-r")) return refuse("wrong partition");
      const id = bundleId(kernel.subarray(0, 64 + kernel.readUInt32BE(12)));
      if (!half) this.store.active = id;
      return { ok: true, partition: name, id, bytes: body.length, sha256: hash };
    }
    if (name === "core" || name === "dongle") {
      if (!half) this.store[name] = hash;
    } else {
      const wants = { loader: "loader-r", recovery: "recovery" }[name];
      if (wants && !body.toString("latin1", 32, 64).includes(wants)) return refuse("wrong partition");
      this.writeRaw(i, body, half);
    }
    return { ok: true, partition: name, bytes: body.length, sha256: hash };
  }
}

// ---------------------------------------------------------------- one test's hub, server and backups

const KNOWN = { mtd0: { status: "known" }, mtd3: { status: "known-4.15.600" } };

async function setup(t, hub = new FakeHub()) {
  const dir = fs.mkdtempSync(path.join(scratch, "run-"));
  const env = { hub, dir, backups: path.join(dir, "backups"), known: KNOWN, steps: [], given: [] };
  const server = http.createServer((req, res) => env.hub.http(req, res));
  server.listen(0, "127.0.0.1");
  await once(server, "listening");
  t.after(() => {
    server.close();
    server.closeAllConnections();
    remove(dir);
  });
  t.mock.method(hubUpdate, "createSsh", () => (...args) => env.hub.ssh(...args));
  t.mock.method(backup, "createBinarySsh", () => ({ exec: (...a) => env.hub.exec(...a), streamToFile: (...a) => env.hub.streamToFile(...a) }));
  t.mock.method(fs, "fsyncSync", () => {}); // layout-r-journal.test.mjs checks these; here they are most of the time
  // Logitech's bytes can't be in the repo, so its two known partitions are made up too. A backup is only read
  // again when one of its files has changed.
  const { verifyLocalBackup, runPreflight, captureBackup } = backup;
  const checked = new Map();
  t.mock.method(backup, "verifyLocalBackup", (d) => {
    const key = `${d} ${fs.readdirSync(d).map((f) => fs.statSync(path.join(d, f)).mtimeMs)}`;
    if (!checked.has(key)) checked.set(key, verifyLocalBackup(d));
    return { ...checked.get(key), knownHashes: env.known };
  });
  t.mock.method(backup, "runPreflight", (o) => { env.given.push(["preflight", o.busyboxPath]); return runPreflight(o); });
  t.mock.method(backup, "captureBackup", (o) => { env.given.push(["capture", o.busyboxPath]); return captureBackup({ ...o, quietGatePollMs: 1 }); });
  env.run = ({ timeouts, onStep, ...options } = {}) => migrateHub({
    host: "hub", keyPath: path.join(scratch, "key"), releaseDir: release.dir, backupBaseDir: env.backups, pythonPath: python,
    recoveryHost: "127.0.0.1", recoveryPort: server.address().port, networkInterfaces: () => ({}),
    // Long, so a slow machine can't run into one. A test about a limit shortens that one.
    timeouts: { connectMs: 9000, stallMs: 9000, replyMs: 9000, busyMs: 9000, bootMs: 9000, writeMs: 9000, rebootMs: 0, pollMs: 1, ...timeouts },
    onStep: (e) => {
      env.steps.push(e.step ? `${e.step} ${e.status}` : e.text);
      onStep?.(e);
    },
    ...options,
  });
  env.names = () => (fs.existsSync(env.backups) ? fs.readdirSync(env.backups).sort() : []);
  env.migration = () => path.join(env.backups, env.names().find((n) => n.endsWith(".migration")));
  env.journal = () => JSON.parse(fs.readFileSync(path.join(env.migration(), "journal.json"), "utf8"));
  /** Every backup file's hash and time. */
  env.saved = () => Object.fromEntries(env.names().filter((n) => !n.endsWith(".migration")).flatMap((n) =>
    fs.readdirSync(path.join(env.backups, n)).map((f) => {
      const file = path.join(env.backups, n, f);
      return [`${n}/${f}`, `${sha256(fs.readFileSync(file))} ${fs.statSync(file).mtimeMs}`];
    })));
  return env;
}

/** A hub and its journal just before the first flash write, to start many cases from. */
async function setupReady(t) {
  const env = await setup(t);
  await assert.rejects(env.run({ onStep: (e) => { if (e.step) throw new Error("stopped"); } }), /stopped/);
  assert.deepEqual(env.hub.log, []);
  const [base, folder, baseHub, saved] = [path.join(env.dir, "base"), env.migration(), env.hub, env.saved()];
  fs.cpSync(folder, base, { recursive: true });
  env.again = () => {
    remove(folder);
    fs.cpSync(base, folder, { recursive: true });
    env.hub = baseHub.clone();
  };
  env.assertBackupUntouched = (label) => assert.deepEqual(env.saved(), saved, label);
  return env;
}

const refusedWith = (code, pattern = /./) => (err) => {
  assert.ok(err instanceof MigrateError, err.stack);
  assert.equal(err.code, code, err.message);
  assert.match(err.message, pattern);
  return true;
};

function assertMoved({ hub, migration }, label) {
  const work = (name) => fs.readFileSync(path.join(migration(), "work", name));
  assert.equal(hub.mode, "layout-r", label);
  const raw = [null, release.files["harmony-hub-loader-layout-r.uImage"], release.files["harmony-hub-recovery.uImage"], work("slim-root-extra.sqfs")];
  for (const i of [1, 2, 3]) assert.ok(hub.part(i).equals(pad(raw[i], hub.part(i).length)), `${label}: mtd${i}`);
  const data = work("mtd4-layout-r.jffs2");
  assert.ok(hub.part(4).subarray(0, data.length).equals(data), `${label}: mtd4`);
  assert.deepEqual(hub.store, {
    core: sha256(release.files["k6s2-core.sqfs"]), dongle: sha256(release.files["k6s2-dongle.sqfs"]), active: release.stage2Id,
    key: "ssh-ed25519 AAAAC3public-bytes owner\n",
  }, label);
  for (const i of [0, 6]) assert.ok(hub.part(i).equals(hub.stock[i]), `${label}: mtd${i}`);
}

function assertRecoveryNeverRepeated({ hub }, label) {
  const loader = hub.log.indexOf("/flash/loader");
  assert.ok(loader < 0 || hub.log.lastIndexOf("/flash/recovery") < loader, `${label}: ${hub.log.join(", ")}`);
}

const RECOVERY_WRITES = ["/flash/recovery", "/flash/loader", "/flash/root", "/flash/data", "/flash/store?erase=1", "/flash/core", "/flash/dongle", "/flash/stage2"];

// ---------------------------------------------------------------- tests

test("a stock hub is moved in the exact order, and nothing is written before Step 0 is done", async (t) => {
  const env = await setup(t);
  const flash = Buffer.from(env.hub.flash);
  const { hub } = env;
  const result = await env.run({
    onStep: (e) => {
      if (e.step !== "stage-recovery" || e.status !== "started") return;
      // Step 0 has passed: the backup and both images are on this computer, and the hub is as it was.
      assert.deepEqual(hub.log, []);
      assert.ok(hub.flash.equals(flash) && !hub.cache.active);
      assert.deepEqual(fs.readdirSync(path.join(env.migration(), "work")).filter((n) => /\.(sqfs|jffs2)$/.test(n)), ["mtd4-layout-r.jffs2", "slim-root-extra.sqfs"]);
      env.savedBefore = env.saved();
    },
  });
  assert.deepEqual(hub.log, ["stage recovery", "write mtd1", "verify mtd1", "restart", ...RECOVERY_WRITES, "/reboot", "recovery key"]);
  assert.deepEqual(env.steps.filter((s) => / (started|done)$/.test(s)), STEPS.flatMap((s) => [`${s} started`, `${s} done`]));
  assertMoved(env, "moved");
  assert.deepEqual(result, { backupDir: env.migration().slice(0, -".migration".length), migrationDir: env.migration() });
  assert.deepEqual(env.saved(), env.savedBefore);

  // Step 0 gets the release's BusyBox, for the preflight and for the backup.
  const busybox = path.join(release.dir, "melodious-hub-3.0.0/third_party/busybox-1.37.0/busybox");
  assert.deepEqual(env.given, [["preflight", busybox], ["capture", busybox]]);
  // The builders run isolated, with their own floor and hash checks left on.
  const work = path.join(env.migration(), "work");
  const [rootArgs, isolated, noBytecode] = JSON.parse(fs.readFileSync(path.join(work, "slim-root-extra.sqfs.argv"), "utf8"));
  const [dataArgs, pin] = JSON.parse(fs.readFileSync(path.join(work, "mtd4-layout-r.jffs2.argv"), "utf8"));
  assert.deepEqual([isolated, noBytecode], [1, 1]);
  assert.deepEqual(rootArgs, ["--mtd3", path.join(result.backupDir, "mtd3.bin"), "--out", path.join(work, "slim-root-extra.sqfs")]);
  assert.deepEqual(dataArgs, ["--backup", result.backupDir, "--payload-dir", path.join(release.dir, "melodious-hub-3.0.0"),
    "--dropbear", path.join(release.dir, "dropbearmulti"), "--dropbear-pin", path.join(work, "dropbearmulti.pin"), "--out", path.join(work, "mtd4-layout-r.jffs2")]);
  assert.equal(pin, `SHA256=${hubUpdate.DROPBEAR_SHA256}\nSIZE=${hubUpdate.DROPBEAR_SIZE}\n`);

  // Over SSH: mtdflash runs detached, nothing is replaced on mtd5, and recovery is out of RAM before the loader goes in.
  assert.ok(hub.commands.includes(`rm -f ${RAM}/mtdflash.rc; sh -c "trap '' HUP; ${RAM}/mtdflash write kernel ${RAM}/harmony-hub-loader.uImage ` +
    `>${RAM}/mtdflash.log 2>&1; echo \\$? >${RAM}/mtdflash.rc" </dev/null >/dev/null 2>&1 &`));
  assert.ok(!hub.commands.some((c) => c.includes("--replace-active")));
  const at = (c) => hub.commands.findIndex((x) => x.startsWith(c));
  assert.ok(at(`rm -rf ${RAM}/k6-stage-recovery ${RAM}/${release.recoveryId}`) < at(`cat > ${RAM}/harmony-hub-loader.uImage`));
  assert.equal(hub.commands.filter((c) => c === "cat /proc/meminfo /proc/mounts").length, hub.uploads.length);
  assert.deepEqual([...hub.ram.keys()], []);

  // Over HTTP: a length and a hash, one connection each, no chunks.
  for (const { target, headers } of hub.posts) {
    const body = { "/flash/recovery": release.files["harmony-hub-recovery.uImage"], "/flash/stage2": release.files["k6s2-layout-r-stage2.tar"] }[target];
    assert.equal(headers.connection, "close");
    assert.equal(headers["transfer-encoding"], undefined);
    if (body) assert.deepEqual([headers["content-length"], headers["x-sha256"]], [String(body.length), sha256(body)]);
    if (/erase|reboot/.test(target)) assert.equal(headers["content-length"], "0");
  }

  // The journal names files and hashes. No key's contents are kept anywhere.
  const journal = env.journal();
  assert.equal(journal.hub.mtd6Sha256, sha256(hub.stock[6]));
  assert.equal(journal.hub.mac, "c8db26000001");
  assert.equal(journal.release.assets["k6s2-dongle.sqfs"].sha256, sha256(release.files["k6s2-dongle.sqfs"]));
  assert.equal(journal.steps.stage2.evidence.id, release.stage2Id);
  assert.equal(journal.keyPath, path.join(scratch, "key"));
  assert.deepEqual(journal.originalBackup, journal.dataBackup);
  for (const name of ["journal.json", "events.log"]) {
    assert.doesNotMatch(fs.readFileSync(path.join(env.migration(), name), "latin1"), /private-bytes|public-bytes|PRIVATE KEY/, name);
  }
  assert.equal(fs.existsSync(path.join(env.migration(), "journal.lock")), false);

  // Asked again about this folder: it is done, and the hub is left alone.
  const { length } = hub.log;
  await env.run({ migrationDir: result.backupDir });
  await assert.rejects(env.run(), refusedWith("already-moved"));
  hub.mode = "recovery"; // later on, for a reason of its own: that is not done, and nothing here is left to do
  for (const migrationDir of [null, result.backupDir]) await assert.rejects(env.run({ migrationDir }), refusedWith("in-recovery"));
  assert.equal(hub.log.length, length);
});

test("hubs this can't move are refused with nothing written", async (t) => {
  const onSix = (stock) => {
    const hub = new FakeHub(makeStock());
    hub.kernel = "6.18.65-harmony-k6s2";
    Buffer.concat(stock).copy(hub.flash);
    return hub;
  };
  const twoSlot = makeStock();
  const spanning = pad(uimage("Linux-6.18.65-harmony-k6s2", Buffer.concat([makeStock()[1].subarray(64, 576), Buffer.alloc(0xf0000)])), 0x1e0000);
  [twoSlot[1], twoSlot[2]] = [spanning.subarray(0, 0xf0000), spanning.subarray(0xf0000)];
  const oneSlot = makeStock();
  oneSlot[1] = pad(release.files["harmony-hub-loader.uImage"], 0xf0000);
  const with_ = (fields) => Object.assign(new FakeHub(), fields);
  const cases = [
    ["two-slot 6.18", onSix(twoSlot), "not-stock"],
    ["one-slot 6.18", onSix(oneSlot), "not-stock"],
    ["32 MB", with_({ memTotal: 30036 }), "memory", /32 MB/],
    ["read-only flash", with_({ flags: "0x800" }), "unsupported", /read-only/],
    ["low mtd5", with_({ cacheFree: 1749 }), "hub-space"],
    ["a foreign active pointer", with_({ cache: { active: "f".repeat(64) } }), "boot-pointer"],
    ["an active pointer no journal here staged", with_({ cache: { active: release.recoveryId } }), "boot-pointer"],
    ["a previous pointer", with_({ cache: { previous: "e".repeat(64) } }), "boot-pointer"],
    ["a staged Logitech update", with_({ ota: "ota=/cache/tempOta\n" }), "ota"],
    ["no tools, and no memory for BusyBox", with_({ memFree: 4000 }), "hub-space", /can't be read.*too little free RAM/],
    ["this computer already on recovery's network", new FakeHub(), "network", /192\.168\.76/,
      { networkInterfaces: () => ({ en5: [{ family: "IPv6", address: "fe80::1" }, { family: "IPv4", address: "192.168.76.101" }] }) }],
    ["a private key where the public one belongs", new FakeHub(), "public-key", /./, { userPublicKeyPath: path.join(scratch, "key") }],
  ];
  for (const [label, hub, code, pattern, options] of cases) {
    const env = await setup(t, hub);
    const flash = Buffer.from(hub.flash);
    await assert.rejects(env.run(options), refusedWith(code, pattern), label);
    assert.ok(hub.log.length === 0 && hub.flash.equals(flash), label);
    assert.deepEqual(env.names(), [], `${label}: refused before the backup`);
    t.mock.restoreAll();
  }

  // 2.6.31 started from mtd2 because mtd1 holds something else: only the backup shows it.
  const half = new FakeHub();
  half.part(1).set(oneSlot[1]);
  let env = await setup(t, half);
  await assert.rejects(env.run(), refusedWith("not-stock", /mtd1\.bin/));
  assert.deepEqual([half.log, env.names().filter((n) => n.endsWith(".migration"))], [[], []]);
  t.mock.restoreAll();

  env = await setup(t);
  env.known = { ...KNOWN, mtd3: { status: "unsupported" } };
  await assert.rejects(env.run(), refusedWith("firmware"));
  assert.deepEqual(env.hub.log, []);
  t.mock.restoreAll();

  // Every upload needs its own size and 1 MiB more.
  env = await setup(t);
  await assert.rejects(env.run({ onStep: (e) => { if (e.step) env.hub.memFree = 1900; } }), refusedWith("hub-memory"));
  assert.deepEqual([env.hub.log, [...env.hub.ram.keys()]], [[], []]);
  t.mock.restoreAll();

  // A warning that has nothing to do with the backup does not stop a verified one.
  env = await setup(t, with_({ flags: "UNAVAILABLE" }));
  await env.run();
  assertMoved(env, "unknown flags");
});

test("a release that doesn't check out is refused before the hub is asked anything", async (t) => {
  const env = await setup(t);
  const { files } = release;
  const other = stage2Tar("Linux-6.18.65-k6s2-r", files["k6s2-core.sqfs"], Buffer.from("another build's dongle pack"));
  const cases = [
    ["no dongle pack", { "k6s2-dongle.sqfs": null }, /k6s2-dongle\.sqfs/],
    ["the two loaders swapped", { "harmony-hub-loader.uImage": files["harmony-hub-loader-layout-r.uImage"] }, /harmony-hub-loader\.uImage/],
    ["the stock-map loader for Layout R", { "harmony-hub-loader-layout-r.uImage": files["harmony-hub-loader.uImage"] }, /layout-r\.uImage/],
    ["a loader as recovery", { "harmony-hub-recovery.uImage": files["harmony-hub-loader.uImage"] }, /recovery\.uImage/],
    ["a stock-map stage-2", { "k6s2-layout-r-stage2.tar": stage2Tar("Linux-6.18.65-k6s2", files["k6s2-core.sqfs"], files["k6s2-dongle.sqfs"]).body }, /Layout R kernel/],
    ["an oversized loader", { "harmony-hub-loader.uImage": uimage("Linux-6.18.65-loader", Buffer.alloc(0xf0000)) }, /too big/],
    ["packs that only fit one at a time", { "k6s2-core.sqfs": Buffer.alloc(2300000), "k6s2-dongle.sqfs": Buffer.alloc(2300000) }, /don't fit/],
    ["a staging tool missing", { "k6s2-staging-tools.tar": tar([["k6-stage", Buffer.from("x")]]) }, /k6-stage-recovery/],
    ["packs from another build", { "k6s2-layout-r-stage2.tar": other.body }, /different builds/],
  ];
  for (const [label, changes, pattern] of cases) {
    const dir = fs.mkdtempSync(path.join(scratch, "release-"));
    writeRelease(dir, Object.fromEntries(Object.entries({ ...files, ...changes }).filter(([, body]) => body)));
    await assert.rejects(env.run({ releaseDir: dir }), refusedWith("release", pattern), label);
    remove(dir);
  }

  const dir = path.join(scratch, "release-damaged");
  fs.cpSync(release.dir, dir, { recursive: true });
  for (const name of [...Object.keys(files), "melodious-hub-3.0.0.zip"]) {
    const good = fs.readFileSync(path.join(dir, name));
    fs.writeFileSync(path.join(dir, name), Buffer.concat([good, Buffer.from(" ")]));
    await assert.rejects(env.run({ releaseDir: dir }), refusedWith("release", /checksum/), name);
    fs.writeFileSync(path.join(dir, name), good);
  }
  // The unpacked folder is what gets built, so a file missing or changed there counts too.
  fs.writeFileSync(path.join(dir, "melodious-hub-3.0.0/build/kernel6-sprint1/tools/build_slim_root.py"), "print('other')\n");
  await assert.rejects(env.run({ releaseDir: dir }), refusedWith("release", /build_slim_root\.py/));
  assert.deepEqual([env.hub.commands, env.hub.log, env.names()], [[], [], []]);
});

test("Step 0 stopped by a build starts over with a new backup, and can use another release", async (t) => {
  const env = await setup(t);
  process.env.FAKE_FREE_KIB = "1200";
  t.after(() => { delete process.env.FAKE_FREE_KIB; });
  await assert.rejects(env.run(), refusedWith("build", /^estimated free space 1200 KiB is below/));
  assert.deepEqual([env.hub.log, [...env.hub.ram.keys()]], [[], []]);
  const saved = env.saved();

  delete process.env.FAKE_FREE_KIB;
  const dir = fs.mkdtempSync(path.join(scratch, "release-"));
  writeRelease(dir, { ...release.files, "harmony-hub-loader.uImage": uimage("Linux-6.18.66-loader", Buffer.alloc(100)) });
  await assert.rejects(env.run({ releaseDir: dir, onStep: (e) => { if (`${e.step} ${e.status}` === "recovery done") throw new Error("stopped"); } }), /stopped/);
  const { backupDir } = await env.run({ releaseDir: dir }); // in recovery now, and the first folder is still not the one to continue
  assert.equal(env.hub.mode, "layout-r");
  assert.match(path.basename(backupDir), /-2$/);
  const now = env.saved();
  for (const [file, was] of Object.entries(saved)) assert.equal(now[file], was, file);
});

test("what the data builder warns about is shown once", async (t) => {
  process.env.FAKE_WARNINGS = "hub_id absent\nauthorized_keys absent";
  t.after(() => { delete process.env.FAKE_WARNINGS; });
  const env = await setup(t);
  await env.run();
  assertMoved(env, "warned");
  assert.deepEqual(env.steps.filter((s) => / absent$/.test(s)), ["Warning: hub_id absent", "Warning: authorized_keys absent"]);
});

test("a hub that writes while it is backed up gets three tries, each in a new folder", async (t) => {
  const env = await setup(t);
  let reads = 0;
  env.hub.onHash = (file) => { if (file === "/dev/mtd4ro" && ++reads === 2) env.hub.part(4)[2] ^= 1; };
  await assert.rejects(env.run({ onStep: (e) => { if (e.step) throw new Error("backed up"); } }), /backed up/);
  assert.deepEqual(env.names().map((n) => n.replace(/^harmony-backup-\d{4}-\d\d-\d\d/, "")), ["", "-2", "-2.migration"]);

  const busy = new FakeHub();
  busy.onHash = (file) => { if (file === "/dev/mtd4ro") busy.part(4)[2]++; };
  const env2 = await setup(t, busy);
  await assert.rejects(env2.run(), refusedWith("hub-busy", /Leave it idle/));
  assert.equal(env2.names().length, 3);
  assert.deepEqual(busy.log, []);
});

test("a write to mtd4 while the backup waits for it costs no second backup", async (t) => {
  const env = await setup(t);
  const { hub } = env;
  const { digestTime } = hub;
  hub.digestTime = () => { if (hub.polls === 1) hub.part(4)[2] ^= 1; return digestTime(); };
  await env.run();
  assertMoved(env, "one write");
  assert.ok(hub.polls >= 3);
  const { originalBackup, dataBackup } = env.journal();
  assert.equal(dataBackup.folder, originalBackup.folder);
  assert.equal(env.names().length, 2);
});

test("a hub that writes to mtd4 every 120 s gets through Step 0 with one backup", async (t) => {
  // It takes as long as a real one did, on a clock of its own. No write may fall between the wait and the last look at
  // mtd4 before the hub is written, whenever in those 120 s the move starts.
  const read = [1.8, 4.3, 4.9, 15.5, 11.6, 11.6, 0.9]; // seconds for one hash or transfer of mtd0 to mtd6
  for (const start of [15, 45, 75, 105]) {
    const hub = new FakeHub();
    let [now, written, next] = [0, 0, start];
    hub.digestTime = () => written;
    for (const name of ["ssh", "exec", "streamToFile"]) {
      hub[name] = (command, ...rest) => {
        now += read[/ \/dev\/mtd(\d)/.exec(command)?.[1]] ?? 3;
        for (; now >= next; next += 120) hub.part(4).writeUInt32BE(written = next, 4096);
        return FakeHub.prototype[name].call(hub, command, ...rest);
      };
    }
    const env = await setup(t, hub);
    await assert.rejects(env.run({ onStep: (e) => { if (e.step) throw new Error("Step 0 is done"); } }), /Step 0 is done/, `${start}`);
    assert.equal(env.names().length, 2, `${start}`);
    t.mock.restoreAll();
  }
});

test("settings changed after the backup are backed up and built again; the first backup stays as it was", async (t) => {
  const env = await setupReady(t);
  env.again();
  env.hub.part(4)[2] = 0x77;
  await env.run();
  assertMoved(env, "changed settings");
  const journal = env.journal();
  assert.notEqual(journal.dataBackup.folder, journal.originalBackup.folder);
  assert.equal(env.hub.part(4).toString("latin1", 2, 66), sha256(fs.readFileSync(path.join(env.backups, journal.dataBackup.folder, "mtd4.bin"))));
  const saved = env.saved();
  assert.ok(Object.keys(saved).some((f) => f.startsWith(`${journal.originalBackup.folder}/`)));

  // A hub that never settles is left alone, still on its old system.
  env.again();
  env.hub.onHash = (file) => { if (file === "/dev/mtd4ro" && env.hub.commands.at(-1).startsWith(`${RAM}/busybox`)) env.hub.part(4)[2]++; };
  await assert.rejects(env.run(), refusedWith("hub-busy", /keep changing/));
  assert.deepEqual(env.hub.log, []);
});

/** Settings change after the first backup, so a second is taken. Then the move stops at `boundary` and its journal is lost. */
async function loseJournal(env, boundary, setting = 0x77) {
  env.again();
  env.hub.part(4)[2] = setting;
  await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === boundary) throw new Error("stopped"); } }), /stopped/);
  const { originalBackup, dataBackup } = env.journal();
  assert.notEqual(dataBackup.folder, originalBackup.folder);
  fs.rmSync(path.join(env.migration(), "journal.json"));
  return [originalBackup, dataBackup].map((b) => path.join(env.backups, b.folder));
}

/** A folder with `from`'s manifest and these changes, which is what a lost journal's backups are told apart by. */
function copyManifest(env, name, from, changes, otherPartition) {
  const manifest = { ...JSON.parse(fs.readFileSync(path.join(from, "manifest.json"), "utf8")), ...changes };
  if (otherPartition) manifest.partitions[otherPartition].localSha256 = "0".repeat(64);
  fs.mkdirSync(path.join(env.backups, name));
  fs.writeFileSync(path.join(env.backups, name, "manifest.json"), JSON.stringify(manifest));
}
const LATER = { createdAt: "2999-01-01T00:00:00.000Z" };

test("journal lost after a second backup, on 3.0: the hub's own record says which one it was moved with", async (t) => {
  const env = await setupReady(t);
  const [first, second] = await loseJournal(env, "final-boot done");
  copyManifest(env, "later", first, LATER, 4); // the newest isn't always the one
  const good = Buffer.from(env.hub.flash);
  env.hub.part(4).write("x", 2);
  await assert.rejects(env.run(), refusedWith("not-confirmed"));
  good.copy(env.hub.flash); // that refusal left nothing behind that stops this run
  await env.run();
  assertMoved(env, "on 3.0");
  assert.equal(env.hub.log.filter((l) => l === "recovery key").length, 1);
  const { originalBackup, dataBackup } = env.journal();
  assert.deepEqual([originalBackup, dataBackup].map((b) => path.join(env.backups, b.folder)), [first, second]);
});

test("journal lost after a second backup, anywhere else: nothing is written until the newest backup is named", async (t) => {
  const env = await setupReady(t);
  let setting = 0x70;
  for (const [boundary, mode] of [["recovery done", "recovery"], ["data done", "recovery"], ["loader done", "stock"]]) {
    await loseJournal(env, boundary, setting++); // with this one there are three
    const [first, newest] = await loseJournal(env, boundary, setting++);
    assert.equal(env.hub.mode, mode);
    const { length } = env.hub.log;
    const flash = Buffer.from(env.hub.flash);
    const moved = path.join(env.dir, "moved", path.basename(first));
    fs.cpSync(first, moved, { recursive: true });
    // Asking again doesn't help, nor does naming the first one, wherever it and the default folder are.
    for (const options of [{}, {}, { migrationDir: first }, { migrationDir: first, backupBaseDir: path.join(env.dir, "none") }, { migrationDir: moved }]) {
      await assert.rejects(env.run(options), (err) => refusedWith("choose-folder", /more than one backup/)(err) && err.message.endsWith(newest), boundary);
    }
    assert.ok(env.hub.log.length === length && env.hub.flash.equals(flash), boundary);

    await env.run({ migrationDir: newest });
    assertMoved({ hub: env.hub, migration: () => `${newest}.migration` }, boundary);
    assertRecoveryNeverRepeated(env, boundary);
    assert.equal(env.hub.part(4).toString("latin1", 2, 66), sha256(fs.readFileSync(path.join(newest, "mtd4.bin"))), boundary);
    for (const dir of env.names().map((n) => path.join(env.backups, n))) if (![first, `${first}.migration`].includes(dir)) remove(dir);
    remove(path.dirname(moved));
  }

  // An older backup, another hub's and one that wasn't verified are no reason to ask.
  env.again();
  await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === "recovery done") throw new Error("stopped"); } }), /stopped/);
  const only = env.migration().slice(0, -".migration".length);
  copyManifest(env, "older", only, { createdAt: "2001-01-01T00:00:00.000Z" });
  copyManifest(env, "another hub", only, LATER, 6);
  copyManifest(env, "not verified", only, { ...LATER, captureVerified: false });
  fs.rmSync(path.join(env.migration(), "journal.json"));
  await env.run();
  assertMoved(env, "only one that counts");

  // A new move never asks, though a clock that was wrong once left a backup that looks newer.
  copyManifest(env, "later", only, LATER);
  env.hub = new FakeHub();
  await env.run();
  assert.equal(env.hub.mode, "layout-r");
});

test("a second backup is found where it was saved: beside the first one, or in the default folder", async (t) => {
  const env = await setupReady(t);
  const first = env.migration().slice(0, -".migration".length);
  for (const [boundary, lost] of [["data done", false], ["final-boot done", true]]) {
    for (const where of ["beside", "default folder, same name", "default folder, other name"]) {
      const label = `${boundary}, ${where}`;
      env.again();
      env.hub.part(4)[2] = 0x77;
      const elsewhere = fs.mkdtempSync(path.join(env.dir, "default-"));
      if (where.endsWith("other name")) fs.mkdirSync(path.join(elsewhere, path.basename(first))); // so that name is taken
      const base = where === "beside" ? env.backups : elsewhere;
      const run = (options) => env.run({ migrationDir: first, backupBaseDir: elsewhere, ...options });
      await assert.rejects(run({ backupBaseDir: base, onStep: (e) => { if (`${e.step} ${e.status}` === boundary) throw new Error("stopped"); } }), /stopped/, label);
      if (lost) fs.rmSync(path.join(env.migration(), "journal.json"));
      await run();
      assertMoved(env, label);
      const second = path.join(base, env.journal().dataBackup.folder);
      assert.equal(env.hub.part(4).toString("latin1", 2, 66), sha256(fs.readFileSync(path.join(second, "mtd4.bin"))), label);
      if (where === "beside") {
        fs.rmSync(path.join(second, "manifest.json"));
        await assert.rejects(run(), refusedWith("backup", /doesn't check out/), label);
      }
      remove(second);
      remove(elsewhere);
    }
  }
});

test("stopped at any step boundary with the power cut, the hub still starts and the next run finishes", async (t) => {
  const env = await setupReady(t);
  for (const lost of [false, true]) {
    for (const boundary of STEPS.flatMap((s) => [`${s} started`, `${s} done`])) {
      const label = `${boundary}${lost ? ", journal lost" : ""}`;
      env.again();
      await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === boundary) throw new Error("stopped"); } }), /stopped/, label);
      assert.equal(fs.existsSync(path.join(env.migration(), "journal.lock")), false, label);
      env.hub.restart();
      assert.notEqual(env.hub.mode, "dead", label);
      if (boundary === "recovery-key done") continue;
      if (lost) fs.rmSync(path.join(env.migration(), "journal.json"));
      await env.run();
      assertMoved(env, label);
      assertRecoveryNeverRepeated(env, label);
      env.assertBackupUntouched(label);
    }
  }
});

test("stopped at one boundary after another with the power on, every step is still done", async (t) => {
  const env = await setupReady(t);
  env.again();
  for (const boundary of STEPS.flatMap((s) => [`${s} started`, `${s} done`])) {
    await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === boundary) throw new Error("stopped"); } }), /stopped/, boundary);
  }
  assertMoved(env, "all boundaries");
  assertRecoveryNeverRepeated(env, "all boundaries");
  // On 2.6.31 both writes to come are checked again each time; only this move's own pointer is replaced.
  const stagings = env.hub.commands.filter((c) => c.startsWith(`${RAM}/k6-stage-recovery `)).map((c) => c.includes(" --replace-active "));
  assert.deepEqual([stagings[0], new Set(stagings.slice(1))], [false, new Set([true])]);
  // Raw partitions that hold their image are not written again. A store that was stopped starts at its erase.
  const written = env.hub.log.filter((l) => /mtd1|flash/.test(l) && !l.startsWith("verify"));
  assert.deepEqual(written.slice(0, 5), ["write mtd1", ...RECOVERY_WRITES.slice(0, 4)]);
  assert.deepEqual(new Set(written.slice(5)), new Set(RECOVERY_WRITES.slice(4)));
  assert.deepEqual(written.slice(-4), RECOVERY_WRITES.slice(4));
});

test("a power cut inside any write leaves a hub that starts, and the next run finishes", async (t) => {
  const env = await setupReady(t);
  const cuts = RECOVERY_WRITES.flatMap((target) => [
    ...(/erase/.test(target) ? [] : [{ target, cut: "upload" }]),
    { target, cut: "write", half: true },
    { target, cut: "reply" },
  ]);
  for (const fault of [{ target: "mtdflash", half: true }, ...cuts]) {
    const label = JSON.stringify(fault);
    env.again();
    const { hub } = env;
    hub.faults.push({ ...fault, powerCut: true });
    await assert.rejects(env.run({ timeouts: { bootMs: 40 } }), undefined, label); // it doesn't answer again during this run
    assert.deepEqual(hub.faults, [], label);
    assert.notEqual(hub.mode, "dead", label);
    hub.unplugged = false;
    await env.run();
    assertMoved(env, label);
    assertRecoveryNeverRepeated(env, label);
    env.assertBackupUntouched(label);
  }
});

test("a hub that loses power once stage-2 is written starts 3.0, and the same run finishes there", async (t) => {
  const env = await setupReady(t);
  const lost = { target: "/flash/stage2", cut: "reply" };
  env.again();
  env.hub.faults.push({ ...lost, powerCut: true, backAfter: 100 });
  const at = {};
  await env.run({ onStep: (e) => { at[`${e.step} ${e.status}`] = Date.now(); } });
  assertMoved(env, "same run");
  assert.deepEqual(env.hub.log.slice(-2), ["/flash/stage2", "recovery key"]); // no second store and no restart
  assert.ok(at["stage2 done"] - at["stage2 started"] < 4500, "found well before bootMs, 9000 here");

  // An earlier run wrote it, and the power goes while this one, with or without that run's journal, is comparing partitions.
  for (const journalLost of [false, true]) {
    env.again();
    env.hub.faults.push(lost);
    await assert.rejects(env.run({ onStep: (e) => { if (/^Writing failed/.test(e.text)) throw new Error("stopped"); } }), /stopped/);
    if (journalLost) fs.rmSync(path.join(env.migration(), "journal.json"));
    const { hub } = env;
    assert.equal(hub.mode, "recovery");
    hub.http = (req, res) => {
      if (req.url.endsWith("=data")) hub.restart();
      return FakeHub.prototype.http.call(hub, req, res);
    };
    await env.run();
    assertMoved(env, `next run, journal lost: ${journalLost}`);
  }

  // Another hub's 3.0 at that address isn't this one's, and neither is 2.6.31.
  for (const other of [Object.assign(new FakeHub(makeStock(2)), { mode: "layout-r" }), new FakeHub()]) {
    env.again();
    env.hub.faults.push({ ...lost, powerCut: true });
    await assert.rejects(env.run({
      timeouts: { bootMs: 40 },
      onStep: (e) => { if (e.step === "stage2") for (const f of ["ssh", "exec"]) env.hub[f] = (...args) => other[f](...args); },
    }), refusedWith("recovery-offline"));
    assert.ok(other.commands.length > 0 && other.log.length === 0);
  }

  // Recovery that goes silent before there is a journal to go by is waited for, as before.
  env.again();
  await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === "recovery done") throw new Error("stopped"); } }), /stopped/);
  let asked = 0;
  env.hub.http = (req, res) => (++asked === 2 ? res.destroy() : FakeHub.prototype.http.call(env.hub, req, res));
  await env.run();
  assertMoved(env, "silent for a moment");
});

test("a reply that never comes: 3.0 is looked for, and a slow write is left alone", async (t) => {
  const env = await setupReady(t);
  const run = async (fault) => {
    env.again();
    env.hub.faults.push({ target: "/flash/stage2", ...fault });
    const start = Date.now();
    await env.run({ timeouts: { stallMs: 1000, replyMs: 60000 } });
    assertMoved(env, JSON.stringify(fault));
    assert.ok(Date.now() - start < 30000, "well before replyMs");
  };
  await run({ silent: true, powerCut: true, backAfter: 100 });
  assert.deepEqual(env.hub.log.slice(-2), ["/flash/stage2", "recovery key"]); // no second store and no restart

  // Recovery has SSH and 3.0's partitions too. With its address given as the hub's, it must not be taken for 3.0.
  let asked = 0;
  const { ssh, exec } = FakeHub.prototype;
  const as3 = (hub) => Object.assign(Object.create(hub), { mode: "layout-r" });
  t.mock.method(FakeHub.prototype, "ssh", async function (...args) {
    if (this.mode !== "recovery") return ssh.apply(this, args);
    asked++;
    return (await ssh.apply(as3(this), args)).replace("-k6s2", "-recovery");
  });
  t.mock.method(FakeHub.prototype, "exec", function (...args) { return exec.apply(this.mode === "recovery" ? as3(this) : this, args); });
  await run({ slow: 2500 });
  assert.ok(asked > 0, "3.0 was looked for meanwhile");
  assert.deepEqual(env.hub.log.slice(-3), ["/flash/stage2", "/reboot", "recovery key"]);
});

test("mtdflash is tried twice, and one left running by an earlier run is waited for", async (t) => {
  const env = await setupReady(t);
  env.again();
  env.hub.faults.push({ target: "mtdflash", half: true, rc: "1" });
  await env.run();
  assertMoved(env, "second try");
  assert.deepEqual(env.hub.log.slice(0, 4), ["stage recovery", "write mtd1", "write mtd1", "verify mtd1"]);

  env.again(); // the second time it stops without an exit code
  env.hub.faults.push({ target: "mtdflash", half: true, rc: "1" }, { target: "mtdflash", half: true });
  await assert.rejects(env.run(), refusedWith("loader", /still starts its old system.*read-back mismatch/));
  assert.ok(!env.hub.log.includes("restart"));
  env.hub.writer = { polls: 3, rc: "0" };
  await env.run();
  assertMoved(env, "left running");
});

test("each reply from recovery is handled as its API means it", async (t) => {
  const env = await setupReady(t);
  const at = async (faults, options) => {
    env.again();
    env.hub.faults.push(...faults);
    await env.run(options);
    assertMoved(env, JSON.stringify(faults));
    assertRecoveryNeverRepeated(env, JSON.stringify(faults));
    return (target) => env.hub.log.filter((l) => l === target).length;
  };
  const target = "/flash/root";

  // Written halfway, or not known: look, then once more. Known to be written: not sent again.
  assert.equal((await at([{ target, status: 500, half: true, error: "mtdflash failed" }]))(target), 2);
  assert.equal((await at([{ target, cut: "upload" }]))(target), 2);
  assert.equal((await at([{ target, cut: "write", half: true }]))(target), 2);
  assert.equal((await at([{ target, cut: "reply" }]))(target), 1);
  assert.equal((await at([{ target, json: '{"ok":true,"parti' }]))(target), 1);
  assert.equal((await at([{ target, hang: true }], { timeouts: { replyMs: 1000 } }))(target), 2);
  // The store's files can't be looked at, so any of its writes starts at the erase again.
  let count = await at([{ target: "/flash/stage2", status: 500, half: true, error: "failed writing" }]);
  assert.deepEqual(["/flash/data", "/flash/store?erase=1", "/flash/core", "/flash/dongle", "/flash/stage2"].map(count), [1, 2, 2, 2, 2]);
  count = await at([{ target, status: 409 }, { target, status: 409 }]);
  assert.equal(count(target), 3);

  const stops = async (faults, code, pattern, options) => {
    env.again();
    env.hub.faults.push(...faults);
    await assert.rejects(env.run(options), refusedWith(code, pattern), JSON.stringify(faults));
    env.hub.faults = [];
    env.hub.busy = 0;
    await env.run();
    assertMoved(env, `after ${JSON.stringify(faults)}`);
  };
  const failed = { target, status: 500, half: true, error: "mtdflash failed" };
  await stops([failed, failed], "write-failed", /mtdflash failed/);
  for (const status of [400, 403, 404]) await stops([{ target, status, error: "SHA-256 mismatch" }], "refused", /SHA-256 mismatch/);
  await stops([{ target, json: { ok: true, partition: "root", sha256: "0".repeat(64) } }], "unexpected-reply");
  await stops([{ target: "/flash/stage2", json: { ok: true, partition: "stage2", sha256: sha256(release.files["k6s2-layout-r-stage2.tar"]), id: "0".repeat(64) } }], "unexpected-reply");
  await stops([{ target: "/flash/store?erase=1", json: { ok: true, partition: "store" } }], "unexpected-reply");
  await stops(Array.from({ length: 5000 }, () => ({ target, status: 409 })), "recovery-busy", /Unplug its power/, { timeouts: { busyMs: 40 } });

  // Busy from the start, then for good.
  env.again();
  await assert.rejects(env.run({ onStep: (e) => { if (e.step === "reboot" && e.status === "done") throw new Error("stopped"); } }), /stopped/);
  env.hub.busy = 5;
  await env.run();
  assertMoved(env, "busy for a while");
  env.again();
  await assert.rejects(env.run({ timeouts: { busyMs: 40 }, onStep: (e) => { if (e.step === "recovery") env.hub.busy = Infinity; } }), refusedWith("recovery-busy"));
});

test("an upload the hub stops reading is given up", async (t) => {
  process.env.FAKE_BLOCKS = "89"; // a full data partition is more than the socket buffers hold
  t.after(() => { delete process.env.FAKE_BLOCKS; });
  const env = await setupReady(t);
  env.again();
  env.hub.faults.push({ target: "/flash/data", hang: true }, { target: "/flash/data", hang: true });
  await assert.rejects(env.run({ timeouts: { stallMs: 300 } }), refusedWith("no-reply", /\/flash\/data: the upload stalled/));
});

test("another hub is refused, on either address and at any point", async (t) => {
  const env = await setupReady(t);
  const other = () => new FakeHub(makeStock(2));

  env.again(); // over SSH, with this hub's folder named
  env.hub = other();
  await assert.rejects(env.run({ migrationDir: env.migration() }), refusedWith("wrong-hub"));
  assert.deepEqual(env.hub.log, []);

  for (const step of ["reboot", "root", "core"]) { // in recovery: after the restart, or by moving the cable
    env.again();
    let swapped = null;
    await assert.rejects(env.run({
      onStep: (e) => {
        if (swapped || e.step !== step || e.status !== (step === "reboot" ? "started" : "done")) return;
        swapped = other();
        swapped.mode = "recovery";
        const { hub } = env;
        env.hub = Object.assign(Object.create(hub), { http: (...args) => swapped.http(...args) });
      },
    }), refusedWith("wrong-hub"), step);
    assert.deepEqual(swapped.log, [], step);
  }

  env.again(); // with no folder named it is a first run, and this hub's folder is left alone
  env.hub = other();
  const [folder, journal] = [env.migration(), env.journal()];
  assert.notEqual((await env.run()).migrationDir, folder);
  assert.equal(env.hub.mode, "layout-r");
  assert.deepEqual(JSON.parse(fs.readFileSync(path.join(folder, "journal.json"), "utf8")), journal);
});

test("recovery is never written once loader-r has been started, even when mtd2 is damaged", async (t) => {
  const env = await setupReady(t);
  for (const lost of [false, true]) {
    env.again();
    await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === "loader-r done") throw new Error("stopped"); } }), /stopped/);
    env.hub.part(2)[0x30000] ^= 1;
    if (lost) fs.rmSync(path.join(env.migration(), "journal.json"));
    const { length } = env.hub.log;
    await assert.rejects(env.run(), refusedWith("recovery-mismatch", /Leave the hub powered/), `lost: ${lost}`);
    assert.equal(env.hub.log.length, length);
  }
  // The journal alone is enough: it says loader-r was started, though its write never began.
  env.again();
  await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === "loader-r started") throw new Error("stopped"); } }), /stopped/);
  env.hub.part(2)[0x30000] ^= 1;
  await assert.rejects(env.run(), refusedWith("recovery-mismatch"));
});

test("a 3.0 that falls back to recovery is restarted once, then gets a new store once, then it stops", async (t) => {
  const env = await setupReady(t);
  const count = (target) => env.hub.log.filter((l) => l === target).length;
  for (const [fallBacks, reboots, erases] of [[1, 2, 1], [2, 3, 2]]) {
    env.again();
    env.hub.fallBacks = fallBacks;
    await env.run();
    assertMoved(env, `${fallBacks}`);
    assert.deepEqual([count("/reboot"), count("/flash/store?erase=1"), count("/flash/data")], [reboots, erases, 1]);
  }
  env.again();
  env.hub.fallBacks = 3;
  await assert.rejects(env.run(), refusedWith("final-boot", /still in recovery/));
  assert.deepEqual([count("/reboot"), count("/flash/store?erase=1")], [3, 2]);

  // 3.0 has started before, so its data is no longer the image that was written, and stays.
  env.hub.part(4)[0x50000] = 0x99;
  env.hub.fallBacks = 0;
  await env.run();
  assertMoved(env, "next run");
  assert.deepEqual([count("/reboot"), count("/flash/data"), env.hub.part(4)[0x50000]], [4, 1, 0x99]);

  // Stopped just after the second erase: what the journal had as done is gone, so all of it is written before a restart.
  env.again();
  env.hub.fallBacks = 2;
  let erases = 0;
  await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === "store done" && ++erases === 2) throw new Error("stopped"); } }), /stopped/);
  const { length } = env.hub.log;
  await env.run();
  assertMoved(env, "second store");
  assert.deepEqual(env.hub.log.slice(length, length + 5), [...RECOVERY_WRITES.slice(4), "/reboot"]);
});

test("the recovery key is the last step, and only that is left when it fails", async (t) => {
  const env = await setupReady(t);
  env.again();
  env.hub.keyFails = true;
  await assert.rejects(env.run(), refusedWith("recovery-key", /The hub works\. One step is left/));
  assert.equal(env.journal().steps["recovery-key"].status, "started");
  env.hub.keyFails = false;
  const { length } = env.hub.log;
  await env.run();
  assertMoved(env, "key saved");
  assert.deepEqual(env.hub.log.slice(length), ["recovery key"]);

  // 3.0 that some other move installed is not this one's.
  env.again();
  await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === "final-boot done") throw new Error("stopped"); } }), /stopped/);
  const good = Buffer.from(env.hub.flash);
  for (const spoil of [() => env.hub.part(4).write("x", 2), ...[1, 2, 3].map((i) => () => { env.hub.part(i)[0x20000] ^= 1; })]) {
    spoil();
    await assert.rejects(env.run(), refusedWith("not-confirmed"), String(spoil));
    good.copy(env.hub.flash);
  }
  assert.ok(!env.hub.log.includes("recovery key"));
});

test("the recovery key is tried again while 3.0 has the store mounted read-only, and for nothing else", async (t) => {
  const env = await setupReady(t);
  const run = (errors, timeouts) => {
    env.again();
    env.hub.faults.push(...errors.map((error) => ({ target: "recovery key", error })));
    return env.run({ timeouts: { storePollMs: 1, ...timeouts } });
  };
  const tries = () => env.hub.log.filter((l) => l === "recovery key").length;
  const stopped = (why) => `Recovery key provisioning stopped: ${why}`;

  const script = fs.readFileSync(new URL("../../build/kernel6-sprint1/tools/stage-recovery-key.sh", import.meta.url), "utf8");
  for (const why of ["the store mount is not writable", "another staging operation is running"]) {
    assert.ok(script.includes(`fail "${why}"`), `stage-recovery-key.sh no longer says "${why}"`);
    await run([stopped(why), stopped(why)]);
    assertMoved(env, why);
    assert.equal(tries(), 3, why);
  }

  for (const error of [stopped(`no OpenSSH public key line in ${RAM}/owner.pub`), stopped("unexpected symlink on the store"), "root@hub: Permission denied (publickey)."]) {
    await assert.rejects(run([error]), (err) => refusedWith("recovery-key", /One step is left/)(err) && err.message.endsWith(error), error);
    assert.equal(tries(), 1, error);
  }

  // One that never becomes writable ends it, with what the hub said.
  await assert.rejects(run(Array(5000).fill(stopped("the store mount is not writable")), { storeBusyMs: 40 }), refusedWith("recovery-key", /not writable$/));
});

test("a move continues only with its own release, backup and folder", async (t) => {
  const env = await setupReady(t);
  env.again();
  const dir = path.join(scratch, "release-other");
  fs.mkdirSync(dir);
  writeRelease(dir, { ...release.files, "harmony-hub-loader.uImage": uimage("Linux-6.18.66-loader", Buffer.alloc(100)) });
  await assert.rejects(env.run({ releaseDir: dir }), refusedWith("other-release", /3\.0\.0/));

  // Two copies of the app at once.
  fs.writeFileSync(path.join(env.migration(), "journal.lock"), `${process.pid}\n`);
  await assert.rejects(env.run(), /already moving this hub/);
  fs.rmSync(path.join(env.migration(), "journal.lock"));

  // Two moves of this hub: say which. Named, it works.
  const twin = path.join(env.backups, "copy");
  fs.cpSync(env.migration().slice(0, -".migration".length), twin, { recursive: true });
  fs.cpSync(env.migration(), `${twin}.migration`, { recursive: true });
  await assert.rejects(env.run(), refusedWith("choose-folder"));
  assert.deepEqual(env.hub.log, []);
  fs.writeFileSync(path.join(twin, "mtd1.bin"), "damaged");
  await assert.rejects(env.run({ migrationDir: twin }), refusedWith("backup", /mtd1\.bin/));
  remove(twin);
  remove(`${twin}.migration`);

  // In recovery with no folder for it here.
  await assert.rejects(env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === "recovery done") throw new Error("stopped"); } }), /stopped/);
  const { length } = env.hub.log;
  await assert.rejects(env.run({ backupBaseDir: path.join(scratch, "elsewhere") }), refusedWith("choose-folder"));
  assert.equal(env.hub.log.length, length);
  await env.run();
  assertMoved(env, "continued");

  // Restored to stock since, whether that move was finished or not, the same hub is moved again with a new backup.
  for (const stopAt of ["", "data done"]) {
    env.hub = new FakeHub();
    const { length: folders } = env.names();
    const run = env.run({ onStep: (e) => { if (`${e.step} ${e.status}` === stopAt) throw new Error("stopped"); } });
    if (stopAt) await assert.rejects(run, /stopped/);
    else await run;
    assert.equal(env.names().length, folders + 2, stopAt);
  }
  const unfinished = path.join(env.backups, env.names().filter((n) => n.endsWith(".migration"))
    .find((n) => JSON.parse(fs.readFileSync(path.join(env.backups, n, "journal.json"))).steps["recovery-key"].status !== "done"));
  env.hub = new FakeHub();
  await assert.rejects(env.run({ migrationDir: unfinished }), refusedWith("restored"));
  assert.deepEqual(env.hub.log, []);
  await env.run();
  assert.equal(env.hub.mode, "layout-r");

  // Back in recovery one day, the older move that never finished doesn't put its settings over today's.
  env.hub.fallBacks = 1;
  env.hub.restart();
  const { length: writes } = env.hub.log;
  await assert.rejects(env.run(), refusedWith("in-recovery"));
  assert.equal(env.hub.log.length, writes);
});

test("a hub that answers nowhere: a first run fails at once, a started one waits for it", async (t) => {
  const env = await setup(t);
  env.hub.mode = "dead";
  await assert.rejects(env.run(), refusedWith("offline", /Connection refused/));
  const ready = await setupReady(t);
  ready.again(); // 3.0 started somewhere else on the network: what SSH said is passed on, and the next run finds it
  await assert.rejects(ready.run({
    timeouts: { bootMs: 40 },
    onStep: (e) => { if (e.step === "final-boot") ready.hub.ssh = ready.hub.exec = async () => { throw new Error("ssh: Permission denied (publickey)."); }; },
  }), refusedWith("offline", /at hub\..*Permission denied/));
  delete ready.hub.ssh;
  delete ready.hub.exec;
  await ready.run();
  assertMoved(ready, "found again");

  ready.again();
  ready.hub.mode = "dead";
  setTimeout(() => { ready.hub.mode = "stock"; }, 30);
  await ready.run({ timeouts: { bootMs: 5000 } });
  assertMoved(ready, "came back");
});

test("the commands do what they should in a real shell", { skip: win }, async (t) => {
  const env = await setup(t);
  await env.run();
  const dir = fs.mkdtempSync(path.join(scratch, "sh-"));
  const command = (start) => env.hub.commands.find((c) => c.startsWith(start)).replaceAll(RAM, dir).replaceAll("/cache/kernel6/boot", `${dir}/boot`);
  const sh = (line) => spawnSync("/bin/sh", ["-c", line], { encoding: "utf8", timeout: 20000, env: { PATH: `${dir}:/usr/bin:/bin` } });
  const script = (name, body) => fs.writeFileSync(path.join(dir, name), `#!/bin/sh\n${body}\n`, { mode: 0o755 });

  // The writer outlives the shell that started it, and leaves its output and exit code behind.
  script("mtdflash", `echo "$@"; [ "$1" = verify ] || while [ ! -e "${dir}/go" ]; do sleep 0.05; done; echo finished; exit 3`);
  script("pidof", "echo 123");
  assert.equal(sh(command("rm -f ")).status, 0);
  const poll = command("p=$(pidof mtdflash)");
  assert.equal(sh(poll).stdout, "running\n");
  fs.writeFileSync(path.join(dir, "go"), "");
  for (let i = 0; i < 500 && !/\d/.test(sh(poll).stdout); i++) await new Promise((r) => setTimeout(r, 20));
  assert.equal(sh(poll).stdout, "3\n");
  assert.equal(fs.readFileSync(path.join(dir, "mtdflash.log"), "utf8"), `write kernel ${dir}/harmony-hub-loader.uImage\nfinished\n`);
  fs.rmSync(path.join(dir, "mtdflash.rc"));
  script("pidof", "exit 1");
  assert.equal(sh(poll).stdout, "\n");
  assert.equal(sh(command(`${RAM}/mtdflash verify`)).stdout, "rc=3\n");

  const pointers = command("cd /cache");
  assert.deepEqual([sh(pointers).status, sh(pointers).stdout], [0, ""]);
  fs.mkdirSync(path.join(dir, "boot"));
  assert.deepEqual([sh(pointers).status, sh(pointers).stdout], [0, ""]);
  fs.writeFileSync(path.join(dir, "boot/active"), "abc\n");
  fs.symlinkSync("gone", path.join(dir, "boot/previous"));
  assert.equal(sh(pointers).stdout, "active=abc\nprevious=\n");
});
