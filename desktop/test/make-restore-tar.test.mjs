import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { createRequire } from "node:module";
import { makeRestoreTar } from "../scripts/make-restore-tar.mjs";

const require = createRequire(import.meta.url);
const {
  STOCK_PARTITIONS,
  BackupError,
  evaluateStockRestoreSuitability,
  captureBackup,
  verifyLocalBackup,
} = require("../src/layout-r-backup.js");

const sha256 = (buf) => crypto.createHash("sha256").update(buf).digest("hex");
const md5 = (buf) => crypto.createHash("md5").update(buf).digest("hex");
const EMPTY_SHA256 = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
const EMPTY_MD5 = "d41d8cd98f00b204e9800998ecf8427e";
// recovery-api.c: RESTORE_TAR_MAX and the seven-member total (no record padding).
const RESTORE_TAR_MAX = 16 * 1024 * 1024 + 64 * 1024;
const EXPECTED_TAR_BYTES = 0x1000000 + 7 * 512 + 1024;

const tmp = () => fs.mkdtempSync(path.join(fs.realpathSync(os.tmpdir()), "melodious-restore-tar-"));

// --- Synthetic stock images (same builders as layout-r-backup.test.mjs) ---

const CRC32_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let j = 0; j < 8; j++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    table[i] = c >>> 0;
  }
  return table;
})();

function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++) c = CRC32_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

function makeSyntheticUimage({ name = "Linux-2.6.31-synthetic", loadAddr = 0x80002000, payloadLen = 512, padTo = 0x0f0000 }) {
  const payload = Buffer.alloc(payloadLen);
  const lzma = Buffer.alloc(13);
  lzma[0] = 0x5d;
  lzma.writeUInt32LE(4096, 1);
  lzma.writeBigUInt64LE(1024n * 1024n, 5);
  lzma.copy(payload, 0);
  for (let i = 13; i < payload.length; i++) payload[i] = (i * 37 + 0x80) & 0xff;
  const hdr = Buffer.alloc(64);
  hdr.writeUInt32BE(0x27051956, 0);
  hdr.writeUInt32BE(payload.length, 12);
  hdr.writeUInt32BE(loadAddr, 16);
  hdr.writeUInt32BE(loadAddr, 20);
  hdr.writeUInt32BE(crc32(payload), 24);
  hdr[28] = 5; // Linux
  hdr[29] = 5; // MIPS
  hdr[30] = 2; // Kernel
  hdr[31] = 3; // LZMA
  hdr.write(name.slice(0, 31), 32, "ascii");
  hdr.writeUInt32BE(crc32(hdr), 4);
  const out = Buffer.alloc(padTo, 0xff);
  hdr.copy(out, 0);
  payload.copy(out, 64);
  return out;
}

function makeSyntheticStockSquashfs(bytesUsed = 1200) {
  const buf = Buffer.alloc(STOCK_PARTITIONS[3].size, 0xff);
  buf.writeUInt32LE(0x73717368, 0); // "hsqs"
  buf.writeUInt16LE(2, 20); // legacy LZMA
  buf.writeUInt16LE(4, 28);
  buf.writeUInt16LE(0, 30);
  buf.writeBigUInt64LE(BigInt(bytesUsed), 40);
  for (let i = 96; i < bytesUsed; i++) buf[i] = i & 0xff;
  buf.fill(0x00, bytesUsed, (bytesUsed + 4095) & ~4095);
  return buf;
}

function makeSyntheticJffs2(size, fillSeed) {
  const buf = Buffer.alloc(size, 0xff);
  buf[0] = 0x19;
  buf[1] = 0x85;
  buf[2] = 0x20;
  buf[3] = fillSeed & 0xff;
  return buf;
}

function makeUstarEntry(name, body, typeflag = "0") {
  const hdr = Buffer.alloc(512, 0);
  hdr.write(name, 0, "utf8");
  hdr.write(typeflag === "5" ? "0000755\0" : "0000644\0", 100, "ascii");
  hdr.write("0000000\0", 108, "ascii");
  hdr.write("0000000\0", 116, "ascii");
  hdr.write(`${body.length.toString(8).padStart(11, "0")}\0`, 124, "ascii");
  hdr.write("00000000000\0", 136, "ascii");
  hdr.fill(0x20, 148, 156);
  hdr[156] = typeflag.charCodeAt(0);
  hdr.write("ustar\0", 257, "ascii");
  hdr.write("00", 263, "ascii");
  let sum = 0;
  for (let i = 0; i < 512; i++) sum += hdr[i];
  hdr.write(`${sum.toString(8).padStart(6, "0")}\0 `, 148, "ascii");
  const pad = (512 - (body.length % 512)) % 512;
  return Buffer.concat([hdr, body, Buffer.alloc(pad, 0)]);
}

function makeStockFixture() {
  const mtd0 = Buffer.alloc(STOCK_PARTITIONS[0].size, 0xaa);
  const tar = Buffer.concat([
    makeUstarEntry("./", Buffer.alloc(0), "5"),
    makeUstarEntry("./codex/test.conf", Buffer.from("ok\n")),
    Buffer.alloc(1024, 0),
  ]);
  return {
    parts: [
      mtd0,
      makeSyntheticUimage({ name: "Linux-2.6.31-syn1" }),
      makeSyntheticUimage({ name: "Linux-2.6.31-syn2" }),
      makeSyntheticStockSquashfs(),
      makeSyntheticJffs2(STOCK_PARTITIONS[4].size, 0x41),
      makeSyntheticJffs2(STOCK_PARTITIONS[5].size, 0x52),
      Buffer.alloc(STOCK_PARTITIONS[6].size, 0x55),
    ],
    tar,
  };
}

function makeTwoSlotFixture(base = makeStockFixture()) {
  const slotSize = STOCK_PARTITIONS[1].size;
  const combined = makeSyntheticUimage({
    name: "Linux-6.18.65-harmony-k6s2",
    loadAddr: 0x80060000,
    payloadLen: slotSize + 1024,
    padTo: slotSize * 2,
  });
  return {
    parts: [
      base.parts[0],
      Buffer.from(combined.subarray(0, slotSize)),
      Buffer.from(combined.subarray(slotSize, slotSize * 2)),
      base.parts[3],
      base.parts[4],
      base.parts[5],
      base.parts[6],
    ],
    tar: base.tar,
  };
}

// --- Fake hub transport so captureBackup produces a genuinely verified folder ---

function buildPreflightText(osrelease) {
  const procMtd = [
    "dev:    size   erasesize  name",
    'mtd0: 00010000 00010000 "u-boot"',
    'mtd1: 000f0000 00010000 "kernel"',
    'mtd2: 000f0000 00010000 "kernel2"',
    'mtd3: 00400000 00010000 "root"',
    'mtd4: 00500000 00010000 "data"',
    'mtd5: 00500000 00010000 "cache"',
    'mtd6: 00010000 00010000 "mfg"',
  ].join("\n");
  return [
    "@@OSRELEASE@@", osrelease,
    "@@VERSION@@", `Linux pimentoblue ${osrelease}`,
    "@@FW_VERSION@@", "4.15.600",
    "@@CMDLINE@@", "console=none",
    "@@MEMINFO@@", "MemTotal: 60928 kB\nMemFree: 16384 kB",
    "@@MTD@@", procMtd,
    "@@MOUNTS@@", "/dev/mtdblock5 /cache jffs2 rw 0 0\n/dev/mtdblock4 /mnt/data jffs2 rw 0 0",
    "@@FLAGS@@", [0, 1, 2, 3, 4, 5, 6].map((i) => `mtd${i}=0xc00`).join("\n"),
    "@@DEVICES@@", [0, 1, 2, 3, 4, 5, 6].map((i) => `mtd${i}=/dev/mtd${i}ro`).join("\n"),
    "@@DF@@", "Filesystem 1K-blocks Used Available Use% Mounted on\n/dev/mtdblock5 5120 780 4340 15% /cache\n/dev/mtdblock4 5120 1200 3920 23% /mnt/data",
    "@@CAP_SHA256@@", `${EMPTY_SHA256}  -`,
    "@@CAP_MD5@@", `${EMPTY_MD5}  -`,
    "@@CAP_TAR@@", "AVAILABLE",
  ].join("\n") + "\n";
}

function makeFakeTransport(fixture, osrelease) {
  const preflightText = buildPreflightText(osrelease);
  const partIndex = (dev) => Number(/^\/dev\/mtd([0-6])(?:ro)?$/.exec(dev)[1]);
  return {
    async exec(command) {
      if (command.startsWith('echo "@@OSRELEASE@@";')) {
        return { stdout: Buffer.from(preflightText, "utf8"), stderr: "" };
      }
      const hm = /^sha256sum (\/dev\/mtd[0-6](?:ro)?)$/.exec(command);
      if (hm) return { stdout: Buffer.from(`${sha256(fixture.parts[partIndex(hm[1])])}  ${hm[1]}\n`), stderr: "" };
      if (/^\{ tar -cf - -C \/data \. ; echo "@@TAR_EXIT=\$\?@@" >&2; \} \| sha256sum$/.test(command)) {
        return { stdout: Buffer.from(`${sha256(fixture.tar)}  -\n`), stderr: "@@TAR_EXIT=0@@\n" };
      }
      throw new Error(`Unexpected exec command: ${command}`);
    },
    async streamToFile(command, destPath) {
      let data;
      if (command.startsWith("cat /dev/mtd")) data = fixture.parts[partIndex(command.slice(4))];
      else if (command === "tar -cf - -C /data .") data = fixture.tar;
      else throw new Error(`Unexpected stream command: ${command}`);
      fs.writeFileSync(destPath, data, { flag: "wx", mode: 0o600 });
      return { bytes: data.length, sha256: sha256(data), md5: md5(data), stderr: "" };
    },
  };
}

// Synthetic bytes can never hash to the hard-coded known stock digests, so a
// captured fixture is verified + stock-2.6.31 but suitable=false under the real
// lists. This wrapper re-runs the real evaluator with the fixture digests as
// the known lists (as layout-r-backup.test.mjs does) to exercise the happy path.
function verifyAsKnownStock(fixture) {
  return (backupDir) => {
    const check = verifyLocalBackup(backupDir);
    if (!check.ok) return check;
    const manifest = JSON.parse(fs.readFileSync(path.join(backupDir, "manifest.json"), "utf8"));
    const ev = evaluateStockRestoreSuitability({
      backupDir,
      osrelease: manifest.preflight.kernel.osrelease,
      captureVerified: true,
      partitionsMatchesStock: manifest.preflight.partitions.matchesStock,
      mtd0Sha256: sha256(fixture.parts[0]),
      mtd3Sha256: sha256(fixture.parts[3]),
      knownMtd0Sha256: [sha256(fixture.parts[0])],
      knownMtd3Sha256: [sha256(fixture.parts[3])],
    });
    return { ...check, startingState: ev.startingState, stockRestoreSuitability: ev.stockRestoreSuitability };
  };
}

async function captureFixtureBackup(dir, fixture, osrelease) {
  const res = await captureBackup({
    transport: makeFakeTransport(fixture, osrelease),
    baseDir: dir,
    now: new Date("2026-12-21T12:00:00Z"),
  });
  assert.equal(res.captureVerified, true);
  assert.equal(verifyLocalBackup(res.backupDir).ok, true);
  return res.backupDir;
}

// --- Strict tar reader: a line-by-line port of recovery-api.c parse_restore_tar ---

function parseTarOctalStrict(buf) {
  let i = 0;
  while (i < buf.length && (buf[i] === 0x20 || buf[i] === 0x00)) i++;
  let v = 0n;
  let digits = 0;
  while (i < buf.length && buf[i] >= 0x30 && buf[i] <= 0x37) {
    v = (v << 3n) | BigInt(buf[i] - 0x30);
    digits++;
    i++;
  }
  while (i < buf.length && (buf[i] === 0x20 || buf[i] === 0x00)) i++;
  if (!digits || i !== buf.length || (buf[0] & 0x80) !== 0) return null;
  return v;
}

const FULL_SIZES = [0x010000, 0x0f0000, 0x0f0000, 0x400000, 0x500000, 0x500000, 0x010000];

function parseRestoreTar(buf) {
  const members = [];
  const seen = new Set();
  let off = 0;
  for (;;) {
    assert.ok(off + 512 <= buf.length, "truncated tar archive (no end-of-archive marker)");
    const hdr = buf.subarray(off, off + 512);
    if (hdr.every((b) => b === 0)) {
      assert.ok(buf.subarray(off).every((b) => b === 0), "garbage after tar end-of-archive marker");
      break;
    }
    assert.equal(hdr.subarray(257, 262).toString("latin1"), "ustar", "not a ustar tar archive");
    const stored = parseTarOctalStrict(hdr.subarray(148, 156));
    assert.notEqual(stored, null, "bad tar header checksum field");
    let sum = 0;
    let ssum = 0;
    for (let i = 0; i < 512; i++) {
      const c = (i >= 148 && i < 156) ? 0x20 : hdr[i];
      sum += c;
      ssum += c > 127 ? c - 256 : c;
    }
    assert.ok(BigInt(sum) === stored || BigInt(ssum) === stored, "tar header checksum mismatch");
    assert.ok(hdr[156] === 0x30 || hdr[156] === 0x00, "symlinks/special entries rejected in tar");
    const sz = parseTarOctalStrict(hdr.subarray(124, 136));
    assert.ok(sz !== null && sz <= 0xffffffffn, "bad tar member size");
    const rawName = hdr.subarray(0, 100).toString("latin1").split("\0")[0];
    const prefix = hdr.subarray(345, 500).toString("latin1").split("\0")[0];
    let name = prefix ? `${prefix}/${rawName}` : rawName;
    if (name.startsWith("./")) name = name.slice(2);
    const idx = FULL_SIZES.findIndex((_, i) => name === `mtd${i}.bin`);
    assert.ok(idx >= 0, `unexpected member in stock backup tar: ${name}`);
    assert.ok(!seen.has(idx), `duplicate member in stock backup tar: ${name}`);
    if (idx === 1 || idx === 2) assert.ok(sz > 0n && sz <= BigInt(FULL_SIZES[idx]), "stock kernel member bad size");
    else assert.equal(sz, BigInt(FULL_SIZES[idx]), "stock member must be exactly full size");
    const dataOff = off + 512;
    const padded = (sz + 511n) & ~511n;
    assert.ok(BigInt(dataOff) + padded <= BigInt(buf.length), "truncated tar member");
    seen.add(idx);
    members.push({ idx, name, headerOff: off, dataOff, size: Number(sz), header: Buffer.from(hdr) });
    off = dataOff + Number(padded);
  }
  assert.equal(members.length, 7, "stock backup tar must contain exactly mtd0.bin..mtd6.bin");
  return members;
}

function assertDeterministicHeader(m) {
  const h = m.header;
  const name = `mtd${m.idx}.bin`;
  assert.equal(h.subarray(0, 100).toString("latin1"), name + "\0".repeat(100 - name.length), "bare flat name");
  assert.equal(h.subarray(100, 108).toString("latin1"), "0000644\0", "mode 0644");
  assert.equal(h.subarray(108, 116).toString("latin1"), "0000000\0", "uid zero");
  assert.equal(h.subarray(116, 124).toString("latin1"), "0000000\0", "gid zero");
  assert.equal(h.subarray(124, 136).toString("latin1"), `${m.size.toString(8).padStart(11, "0")}\0`, "size octal");
  assert.equal(h.subarray(136, 148).toString("latin1"), "00000000000\0", "mtime zero");
  assert.match(h.subarray(148, 156).toString("latin1"), /^[0-7]{6}\0 $/, "checksum format");
  assert.equal(h[156], 0x30, "typeflag '0'");
  assert.ok(h.subarray(157, 257).every((b) => b === 0), "linkname zero");
  assert.equal(h.subarray(257, 263).toString("latin1"), "ustar\0", "magic");
  assert.equal(h.subarray(263, 265).toString("latin1"), "00", "version");
  assert.ok(h.subarray(265, 512).every((b) => b === 0), "uname/gname/dev/prefix/pad zero");
}

const suitableStub = () => ({
  ok: true,
  startingState: "stock-2.6.31",
  stockRestoreSuitability: { suitable: true, status: "stock-restore-candidate", reasons: [] },
});

function writePlainBackup(dir) {
  fs.mkdirSync(dir, { recursive: true });
  for (const p of STOCK_PARTITIONS) {
    fs.writeFileSync(path.join(dir, p.file), Buffer.alloc(p.size, p.index + 1));
  }
  return dir;
}

test("valid stock backup packs exactly seven flat deterministic members", async () => {
  const dir = tmp();
  try {
    const fixture = makeStockFixture();
    const backupDir = await captureFixtureBackup(dir, fixture, "2.6.31-g89d565c");
    // Clutter that must never be packed.
    fs.writeFileSync(path.join(backupDir, ".DS_Store"), "junk");
    fs.writeFileSync(path.join(backupDir, "._mtd0.bin"), "junk");
    fs.writeFileSync(path.join(backupDir, "notes.txt"), "junk");
    assert.ok(fs.existsSync(path.join(backupDir, "manifest.json")));
    assert.ok(fs.existsSync(path.join(backupDir, "data-backup.tar")));

    const verifyBackup = verifyAsKnownStock(fixture);
    const out1 = path.join(dir, "restore-1.tar");
    const out2 = path.join(dir, "restore-2.tar");
    const r1 = makeRestoreTar({ backupDir, outPath: out1, verifyBackup });
    const r2 = makeRestoreTar({ backupDir, outPath: out2, verifyBackup });

    const tar1 = fs.readFileSync(out1);
    assert.equal(r1.bytes, EXPECTED_TAR_BYTES);
    assert.equal(tar1.length, EXPECTED_TAR_BYTES);
    assert.ok(r1.bytes <= RESTORE_TAR_MAX);
    assert.equal(r1.sha256, sha256(tar1));
    assert.equal(fs.readFileSync(r1.sha256Path, "utf8"), `${r1.sha256}  ${path.basename(out1)}\n`);
    // Deterministic: same backup bytes in, same tar bytes out.
    assert.equal(r2.sha256, r1.sha256);
    assert.ok(fs.readFileSync(out2).equals(tar1));

    const members = parseRestoreTar(tar1);
    assert.deepEqual(members.map((m) => m.name),
      ["mtd0.bin", "mtd1.bin", "mtd2.bin", "mtd3.bin", "mtd4.bin", "mtd5.bin", "mtd6.bin"]);
    for (const m of members) {
      assertDeterministicHeader(m);
      assert.ok(
        tar1.subarray(m.dataOff, m.dataOff + m.size).equals(fs.readFileSync(path.join(backupDir, m.name))),
        `${m.name} payload is byte-identical to the backup file`);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("real verification refuses a synthetic stock backup at the known-hash suitability gate", async () => {
  const dir = tmp();
  try {
    const backupDir = await captureFixtureBackup(dir, makeStockFixture(), "2.6.31-g89d565c");
    const check = verifyLocalBackup(backupDir);
    assert.equal(check.ok, true);
    assert.equal(check.startingState, "stock-2.6.31");
    assert.equal(check.stockRestoreSuitability.suitable, false);
    const out = path.join(dir, "restore.tar");
    assert.throws(() => makeRestoreTar({ backupDir, outPath: out }), /not suitable for stock restore/);
    assert.equal(fs.existsSync(out), false);
    assert.equal(fs.existsSync(`${out}.sha256`), false);
    assert.equal(fs.existsSync(`${out}.new`), false);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("refuses two-slot, tampered, missing-partition and wrong-size backups", async () => {
  const dir = tmp();
  try {
    // Two-slot 6.18 capture: verified as a capture, never a stock restore set.
    const twoSlot = makeTwoSlotFixture();
    const twoSlotDir = await captureFixtureBackup(dir, twoSlot, "6.18.65-harmony-k6s2");
    assert.throws(
      () => makeRestoreTar({ backupDir: twoSlotDir, outPath: path.join(dir, "two.tar"), verifyBackup: verifyAsKnownStock(twoSlot) }),
      /starting state is two-slot-6\.18/);
    assert.throws(
      () => makeRestoreTar({ backupDir: twoSlotDir, outPath: path.join(dir, "two.tar") }),
      /starting state is two-slot-6\.18/);

    // Tampered after capture.
    const fixture = makeStockFixture();
    const stockDir = await captureFixtureBackup(dir, fixture, "2.6.31-g89d565c");
    const mtd3Path = path.join(stockDir, "mtd3.bin");
    const mtd3 = fs.readFileSync(mtd3Path);
    mtd3[500] ^= 0x01;
    fs.writeFileSync(mtd3Path, mtd3);
    assert.throws(
      () => makeRestoreTar({ backupDir: stockDir, outPath: path.join(dir, "tampered.tar"), verifyBackup: verifyAsKnownStock(fixture) }),
      /failed verification/);

    // Missing partition and wrong size, past a stubbed suitable verdict: the
    // packer's own member checks must still refuse.
    const plain = writePlainBackup(path.join(dir, "plain"));
    fs.rmSync(path.join(plain, "mtd5.bin"));
    assert.throws(
      () => makeRestoreTar({ backupDir: plain, outPath: path.join(dir, "missing.tar"), verifyBackup: suitableStub }),
      /missing mtd5\.bin/);

    const plain2 = writePlainBackup(path.join(dir, "plain2"));
    fs.truncateSync(path.join(plain2, "mtd2.bin"), 1024);
    assert.throws(
      () => makeRestoreTar({ backupDir: plain2, outPath: path.join(dir, "short.tar"), verifyBackup: suitableStub }),
      /mtd2\.bin is 1024 bytes, expected exactly/);

    for (const name of ["two.tar", "tampered.tar", "missing.tar", "short.tar"]) {
      assert.equal(fs.existsSync(path.join(dir, name)), false, name);
      assert.equal(fs.existsSync(path.join(dir, `${name}.sha256`)), false, name);
      assert.equal(fs.existsSync(path.join(dir, `${name}.new`)), false, name);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("refuses an existing output, sha256 sidecar or stale .new file without touching it", () => {
  const dir = tmp();
  try {
    const plain = writePlainBackup(path.join(dir, "plain"));
    for (const suffix of ["", ".sha256", ".new"]) {
      const out = path.join(dir, `restore${suffix ? "-x" : ""}.tar`);
      const blocker = `${out}${suffix}`;
      fs.writeFileSync(blocker, "keep me");
      assert.throws(
        () => makeRestoreTar({ backupDir: plain, outPath: out, verifyBackup: suitableStub }),
        /Refusing to overwrite existing file/);
      assert.equal(fs.readFileSync(blocker, "utf8"), "keep me");
      fs.rmSync(blocker);
    }
    // Unblocked, the same folder packs fine.
    const out = path.join(dir, "ok.tar");
    const res = makeRestoreTar({ backupDir: plain, outPath: out, verifyBackup: suitableStub });
    assert.equal(res.bytes, EXPECTED_TAR_BYTES);
    parseRestoreTar(fs.readFileSync(out));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("CLI prints usage, and refuses through the real verifier leaving no output", async () => {
  const dir = tmp();
  try {
    const script = path.join(import.meta.dirname, "../scripts/make-restore-tar.mjs");
    const run = (args) => spawnSync(process.execPath, [script, ...args], { encoding: "utf8" });

    const help = run(["--help"]);
    assert.equal(help.status, 0);
    assert.match(help.stdout, /--backup <folder> --out <file\.tar>/);

    const missing = run([]);
    assert.equal(missing.status, 2);
    assert.match(missing.stdout, /Usage:/);

    const backupDir = await captureFixtureBackup(dir, makeStockFixture(), "2.6.31-g89d565c");
    const out = path.join(dir, "cli.tar");
    const refused = run(["--backup", backupDir, "--out", out]);
    assert.equal(refused.status, 1);
    assert.match(refused.stderr, /not suitable for stock restore/);
    assert.equal(fs.existsSync(out), false);
    assert.equal(fs.existsSync(`${out}.sha256`), false);
    assert.equal(fs.existsSync(`${out}.new`), false);

    fs.writeFileSync(out, "keep me");
    const blocked = run(["--backup", backupDir, "--out", out]);
    assert.equal(blocked.status, 1);
    assert.match(blocked.stderr, /Refusing to overwrite existing file/);
    assert.equal(fs.readFileSync(out, "utf8"), "keep me");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
