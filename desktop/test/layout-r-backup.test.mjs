import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { createRequire } from "node:module";
import { createFakeHubEnv } from "./helpers/fake-ssh.mjs";

const require = createRequire(import.meta.url);
const {
  STOCK_PARTITIONS,
  TOTAL_FLASH_BYTES,
  MIN_MEM_TOTAL_KB,
  KNOWN_MTD0_SHA256,
  KNOWN_MTD3_SHA256,
  BackupError,
  createBinarySsh,
  evaluateStockRestoreSuitability,
  runPreflight,
  captureBackup,
  verifyLocalBackup,
} = require("../src/layout-r-backup.js");

const { tmp, writeKey, writeFakeSshScript } = createFakeHubEnv();
const win = process.platform === "win32";

const sha256 = (buf) => crypto.createHash("sha256").update(buf).digest("hex");
const md5 = (buf) => crypto.createHash("md5").update(buf).digest("hex");
const EMPTY_SHA256 = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
const EMPTY_MD5 = "d41d8cd98f00b204e9800998ecf8427e";

const STOCK_PROC_MTD = [
  "dev:    size   erasesize  name",
  'mtd0: 00010000 00010000 "u-boot"',
  'mtd1: 000f0000 00010000 "kernel"',
  'mtd2: 000f0000 00010000 "kernel2"',
  'mtd3: 00400000 00010000 "root"',
  'mtd4: 00500000 00010000 "data"',
  'mtd5: 00500000 00010000 "cache"',
  'mtd6: 00010000 00010000 "mfg"',
].join("\n");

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

function makeLzmaHeader(uncompBytes = 1024 * 1024) {
  const h = Buffer.alloc(13);
  h[0] = 0x5d;
  h.writeUInt32LE(4096, 1);
  h.writeBigUInt64LE(BigInt(uncompBytes), 5);
  return h;
}

function makeSyntheticUimage({ name = "Linux-2.6.31-synthetic", loadAddr = 0x80002000, payloadLen = 256, padTo = 0x0f0000 }) {
  const payload = Buffer.alloc(payloadLen);
  makeLzmaHeader().copy(payload, 0);
  // Include NUL and invalid UTF-8 bytes so binary-safety tests catch decoding bugs.
  for (let i = 13; i < payload.length; i++) payload[i] = (i * 37 + 0x80) & 0xff;
  if (payloadLen > 20) {
    payload[13] = 0x00;
    payload[14] = 0xff;
    payload[15] = 0xfe;
    payload[16] = 0xc0;
    payload[17] = 0xaf;
  }
  const hdr = Buffer.alloc(64);
  hdr.writeUInt32BE(0x27051956, 0);
  hdr.writeUInt32BE(0, 4);
  hdr.writeUInt32BE(0, 8);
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
  if (padTo === null) return Buffer.concat([hdr, payload]);
  const out = Buffer.alloc(padTo, 0xff);
  hdr.copy(out, 0);
  payload.copy(out, 64);
  return out;
}

function makeSyntheticStockSquashfs(bytesUsed = 1024) {
  const buf = Buffer.alloc(STOCK_PARTITIONS[3].size, 0xff);
  buf.writeUInt32LE(0x73717368, 0); // "hsqs"
  buf.writeUInt16LE(2, 20); // legacy LZMA
  buf.writeUInt16LE(4, 28); // major
  buf.writeUInt16LE(0, 30); // minor
  buf.writeBigUInt64LE(BigInt(bytesUsed), 40);
  // Put raw binary marker bytes inside used area.
  for (let i = 96; i < bytesUsed; i++) buf[i] = i & 0xff;
  const align = (bytesUsed + 4095) & ~4095;
  buf.fill(0x00, bytesUsed, align);
  return buf;
}

function makeSyntheticJffs2(size, fillSeed) {
  const buf = Buffer.alloc(size, 0xff);
  buf[0] = 0x19;
  buf[1] = 0x85;
  buf[2] = 0x20;
  buf[3] = fillSeed & 0xff;
  buf[4] = 0x00;
  buf[5] = 0xff;
  buf[6] = 0xfe;
  return buf;
}

function makeUstarEntry(name, body, typeflag = "0") {
  const hdr = Buffer.alloc(512, 0);
  hdr.write(name, 0, Math.min(100, name.length), "utf8");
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

function makeSyntheticTar(entries = [
  { name: "./", body: Buffer.alloc(0), typeflag: "5" },
  { name: "./codex/test.conf", body: Buffer.from([0x00, 0x01, 0xfe, 0xff, 0x6f, 0x6b]), typeflag: "0" },
]) {
  return Buffer.concat([...entries.map((e) => makeUstarEntry(e.name, e.body, e.typeflag)), Buffer.alloc(1024, 0)]);
}

function makeStockFixture() {
  const mtd0 = Buffer.alloc(STOCK_PARTITIONS[0].size, 0xaa);
  mtd0[0] = 0x00;
  mtd0[1] = 0xff;
  mtd0[2] = 0xfe;
  const mtd1 = makeSyntheticUimage({ name: "Linux-2.6.31-syn1", loadAddr: 0x80002000, payloadLen: 512 });
  const mtd2 = makeSyntheticUimage({ name: "Linux-2.6.31-syn2", loadAddr: 0x80002000, payloadLen: 512 });
  const mtd3 = makeSyntheticStockSquashfs(1200);
  const mtd4 = makeSyntheticJffs2(STOCK_PARTITIONS[4].size, 0x41);
  const mtd5 = makeSyntheticJffs2(STOCK_PARTITIONS[5].size, 0x52);
  const mtd6 = Buffer.alloc(STOCK_PARTITIONS[6].size, 0x55);
  return {
    parts: [mtd0, mtd1, mtd2, mtd3, mtd4, mtd5, mtd6],
    tar: makeSyntheticTar(),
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
      base.parts[0], // shared mtd0
      combined.subarray(0, slotSize),
      combined.subarray(slotSize, slotSize * 2),
      base.parts[3], // shared mtd3
      base.parts[4],
      base.parts[5],
      base.parts[6],
    ],
    tar: base.tar,
  };
}

function buildPreflightText({
  osrelease = "2.6.31-g89d565c",
  fwVersion = "4.15.600",
  memTotalKb = 60928,
  memFreeKb = 16384,
  procMtd = STOCK_PROC_MTD,
  mounts = "/dev/mtdblock5 /cache jffs2 rw,relatime 0 0\n/dev/mtdblock4 /mnt/data jffs2 rw,relatime 0 0",
  flags = Object.fromEntries([0, 1, 2, 3, 4, 5, 6].map((i) => [`mtd${i}`, "0xc00"])),
  devices = Object.fromEntries([0, 1, 2, 3, 4, 5, 6].map((i) => [`mtd${i}`, `/dev/mtd${i}ro`])),
  df = "Filesystem 1K-blocks Used Available Use% Mounted on\n/dev/mtdblock5 5120 780 4340 15% /cache\n/dev/mtdblock4 5120 1200 3920 23% /mnt/data",
  hasSha256 = true,
  hasMd5 = true,
  hasTar = true,
} = {}) {
  const flagLines = [0, 1, 2, 3, 4, 5, 6].map((i) => `mtd${i}=${flags[`mtd${i}`] ?? "UNAVAILABLE"}`).join("\n");
  const devLines = [0, 1, 2, 3, 4, 5, 6].map((i) => `mtd${i}=${devices[`mtd${i}`] ?? "UNAVAILABLE"}`).join("\n");
  return [
    "@@OSRELEASE@@",
    osrelease,
    "@@VERSION@@",
    `Linux pimentoblue ${osrelease}`,
    "@@FW_VERSION@@",
    fwVersion,
    "@@CMDLINE@@",
    "console=none init=/sbin/init mem=64M mtdparts=ar7240-nor0:64k(u-boot),960k(kernel),960k(kernel2),4096k(root),5120k(data),5120k(cache),64k(mfg)",
    "@@MEMINFO@@",
    memTotalKb === null ? `MemFree: ${memFreeKb} kB` : `MemTotal: ${memTotalKb} kB\nMemFree: ${memFreeKb} kB`,
    "@@MTD@@",
    procMtd,
    "@@MOUNTS@@",
    mounts,
    "@@FLAGS@@",
    flagLines,
    "@@DEVICES@@",
    devLines,
    "@@DF@@",
    df === null ? "UNAVAILABLE" : df,
    "@@CAP_SHA256@@",
    hasSha256 ? `${EMPTY_SHA256}  -` : "UNAVAILABLE",
    "@@CAP_MD5@@",
    hasMd5 ? `${EMPTY_MD5}  -` : "UNAVAILABLE",
    "@@CAP_TAR@@",
    hasTar ? "AVAILABLE" : "UNAVAILABLE",
  ].join("\n") + "\n";
}

// The wait for the hub's periodic write. It only asks for one file's modification time, so this exact command, with
// or without a BusyBox in front, is allowed below. Any other use of stat still is not.
const GATE_COMMAND = /^(?:'[^']+' )?stat -c %Y \/data\/dailydigest\/DailyDigest\.json$/;

function assertReadOnlyCommands(commands) {
  assert.ok(commands.length > 0, "expected at least one recorded remote command");
  for (const cmd of commands) {
    if (GATE_COMMAND.test(cmd)) continue;
    assert.doesNotMatch(
      cmd,
      /\b(rm|mv|cp|mkdir|rmdir|chmod|chown|dd|mtdflash|mount|umount|reboot|poweroff|halt|realpath|flock|mktemp|readlink|stat|gzip|gunzip|base64|python|wget|curl|nc)\b/,
      `unexpected mutating or extra-applet command: ${cmd}`,
    );
    // Strip harmless read-only redirections before checking for output redirects.
    const stripped = cmd
      .replace(/2>\/dev\/null/g, "")
      .replace(/<\/dev\/null/g, "")
      .replace(/>\/dev\/null/g, "")
      .replace(/>&2/g, "")
      .replace(/2>&1/g, "");
    assert.doesNotMatch(stripped, /[<>]/, `unexpected redirection in read-only command: ${cmd}`);
  }
}

function makeFakeTransport(fixture, preflightOpts = {}, hooks = {}) {
  const commands = [];
  const hashCounts = new Map();
  const preflightText = buildPreflightText(preflightOpts);
  const tarHash = (alg) => (alg === "sha256" ? sha256(fixture.tar) : md5(fixture.tar));

  function partIndexFromDev(dev) {
    const m = /^\/dev\/mtd([0-6])(?:ro)?$/.exec(dev);
    return m ? Number(m[1]) : null;
  }

  return {
    commands,
    async exec(command) {
      commands.push(command);
      if (command.startsWith('echo "@@OSRELEASE@@";')) {
        return { stdout: Buffer.from(preflightText, "utf8"), stderr: "" };
      }
      const hm = /^(sha256sum|md5sum) (\/dev\/mtd[0-6](?:ro)?)$/.exec(command);
      if (hm) {
        const alg = hm[1] === "sha256sum" ? "sha256" : "md5";
        const dev = hm[2];
        const idx = partIndexFromDev(dev);
        const count = (hashCounts.get(idx) || 0) + 1;
        hashCounts.set(idx, count);
        if (hooks.onHash) {
          const override = hooks.onHash({ idx, alg, count, dev, data: fixture.parts[idx] });
          if (override) return override;
        }
        const digest = alg === "sha256" ? sha256(fixture.parts[idx]) : md5(fixture.parts[idx]);
        return { stdout: Buffer.from(`${digest}  ${dev}\n`, "utf8"), stderr: "" };
      }
      const tm = /^\{ tar -cf - -C \/data \. ; echo "@@TAR_EXIT=\$\?@@" >&2; \} \| (sha256sum|md5sum)$/.exec(command);
      if (tm) {
        const alg = tm[1] === "sha256sum" ? "sha256" : "md5";
        if (hooks.onTarHash) {
          const override = hooks.onTarHash({ alg, data: fixture.tar });
          if (override) return override;
        }
        return { stdout: Buffer.from(`${tarHash(alg)}  -\n`, "utf8"), stderr: "@@TAR_EXIT=0@@\n" };
      }
      if (GATE_COMMAND.test(command) && hooks.onStat) return { stdout: Buffer.from(`${hooks.onStat()}\n`), stderr: "" };
      throw new Error(`Unexpected exec command: ${command}`);
    },
    async streamToFile(command, destPath) {
      commands.push(command);
      let data;
      let stderr = "";
      if (command.startsWith("cat /dev/mtd")) {
        const idx = partIndexFromDev(command.slice(4));
        if (hooks.onStreamPart) {
          const override = hooks.onStreamPart({ idx, destPath, data: fixture.parts[idx] });
          if (override?.error) {
            if (override.partial) fs.writeFileSync(destPath, override.partial);
            const err = new BackupError(override.error);
            err.bytesWritten = override.partial ? override.partial.length : 0;
            throw err;
          }
          data = override?.data ?? fixture.parts[idx];
        } else {
          data = fixture.parts[idx];
        }
      } else if (command === "tar -cf - -C /data .") {
        if (hooks.onStreamTar) {
          const override = hooks.onStreamTar({ destPath, data: fixture.tar });
          if (override?.error) {
            const err = new BackupError(override.error);
            err.bytesWritten = 0;
            throw err;
          }
          data = override?.data ?? fixture.tar;
          stderr = override?.stderr ?? "";
        } else {
          data = fixture.tar;
        }
      } else {
        throw new Error(`Unexpected stream command: ${command}`);
      }
      fs.writeFileSync(destPath, data, { flag: "wx", mode: 0o600 });
      return { bytes: data.length, sha256: sha256(data), md5: md5(data), stderr };
    },
  };
}

test("known stock reference SHA-256 constants match the documented values", () => {
  assert.deepEqual(KNOWN_MTD0_SHA256, ["a9be175ce0730171fc6cdf1a01f9b07c983d9099637cbd7a3a4d47238188115a"]);
  assert.deepEqual(KNOWN_MTD3_SHA256, ["795dfddfccebbf04438c0d59cbf7bbd99ba2bef6e17805e418424cedb163b053"]);
  assert.equal(MIN_MEM_TOTAL_KB, 40000);
  assert.equal(STOCK_PARTITIONS.reduce((sum, p) => sum + p.size, 0), TOTAL_FLASH_BYTES);
});

test("stock 2.6.31 capture with md5sum-only and missing flags distinguishes unknown writability and verifies locally", async () => {
  const dir = tmp();
  try {
    const fixture = makeStockFixture();
    const transport = makeFakeTransport(fixture, {
      osrelease: "2.6.31-g89d565c",
      hasSha256: false,
      hasMd5: true,
      hasTar: true,
      flags: {}, // stock 2.6.31 may lack /sys/class/mtd/mtd*/flags
      devices: Object.fromEntries([0, 1, 2, 3, 4, 5, 6].map((i) => [`mtd${i}`, `/dev/mtd${i}`])),
    });
    const res = await captureBackup({ transport, baseDir: dir, now: new Date("2026-12-21T12:00:00Z") });
    assertReadOnlyCommands(transport.commands);
    assert.equal(res.captureVerified, true);
    assert.equal(res.ok, false); // unknown writability and synthetic mtd0/mtd3 hashes prevent ok=true
    assert.equal(res.preflight.writability.status, "unknown");
    assert.equal(res.preflight.writability.mtd1, "unknown");
    assert.equal(res.preflight.writability.mtd5, "unknown");
    assert.equal(res.preflight.mountedFreeSpace.mtd5MountedFreeKb, 4340);
    assert.equal(res.preflight.capabilities.sha256sum, false);
    assert.equal(res.startingState, "stock-2.6.31");
    assert.equal(res.manifest.atomicSnapshot, false);
    assert.equal(res.stockRestoreSuitability.lzmaFullDecodeChecked, false);
    assert.equal(res.stockRestoreSuitability.mtd1Inspection.validStock, true);
    assert.equal(res.stockRestoreSuitability.mtd2Inspection.validStock, true);
    assert.equal(res.stockRestoreSuitability.mtd3Inspection.validStock, true);
    // Production checks refuse synthetic mtd0/mtd3 hashes instead of weakening checks for fixtures.
    assert.equal(res.knownHashes.mtd0.status, "unsupported");
    assert.equal(res.knownHashes.mtd3.status, "unsupported");
    assert.equal(res.stockRestoreSuitability.suitable, false);
    // mtd3.bin stays raw and byte-identical for #719.
    assert.deepEqual(fs.readFileSync(path.join(res.backupDir, "mtd3.bin")), fixture.parts[3]);
    assert.ok(fs.existsSync(path.join(res.backupDir, "data-backup.tar")));
    assert.ok(fs.existsSync(path.join(res.backupDir, "SHA256SUMS.txt")));
    assert.ok(fs.existsSync(path.join(res.backupDir, "MD5_LOCAL.txt")));
    // Manifest must not leak member paths from /data.
    assert.doesNotMatch(fs.readFileSync(path.join(res.backupDir, "manifest.json"), "utf8"), /test\.conf/);
    const recheck = verifyLocalBackup(res.backupDir);
    assert.equal(recheck.ok, true);
    assert.equal(recheck.verified, true);
    assert.equal(recheck.startingState, "stock-2.6.31");
    assert.equal(recheck.stockRestoreSuitability.suitable, false);

    // Pure evaluator confirms stock-restore-candidate when mtd0 and mtd3 match known digests.
    const matched = evaluateStockRestoreSuitability({
      backupDir: res.backupDir,
      osrelease: "2.6.31-g89d565c",
      captureVerified: true,
      partitionsMatchesStock: true,
      mtd0Sha256: sha256(fixture.parts[0]),
      mtd3Sha256: sha256(fixture.parts[3]),
      knownMtd0Sha256: [sha256(fixture.parts[0])],
      knownMtd3Sha256: [sha256(fixture.parts[3])],
    });
    assert.equal(matched.stockRestoreSuitability.suitable, true);
    assert.equal(matched.stockRestoreSuitability.status, "stock-restore-candidate");
    assert.equal(matched.stockRestoreSuitability.lzmaFullDecodeChecked, false);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("two-slot 6.18 sharing stock labels, mtd0, and mtd3 is verified as a capture but never a stock restore set", async () => {
  const dir = tmp();
  try {
    const fixture = makeTwoSlotFixture();
    const transport = makeFakeTransport(fixture, {
      osrelease: "6.18.65-harmony-k6s2",
      fwVersion: "",
      mounts: "/dev/mtdblock4 /raw-data jffs2 rw,relatime 0 0",
      df: "Filesystem 1K-blocks Used Available Use% Mounted on\n/dev/mtdblock4 5120 4364 756 85% /raw-data\ntmpfs 16384 0 16384 0% /cache",
      hasSha256: true,
      hasMd5: true,
      hasTar: true,
    });
    const res = await captureBackup({ transport, baseDir: dir, now: new Date("2026-12-21T12:00:00Z") });
    assertReadOnlyCommands(transport.commands);
    assert.equal(res.captureVerified, true);
    assert.equal(res.preflight.writability.status, "writable");
    // tmpfs mounted at /cache must not be reported as mtd5 flash space.
    assert.equal(res.preflight.mountedFreeSpace.mtd5MountedFreeKb, null);
    assert.equal(res.preflight.mountedFreeSpace.dataMountedFreeKb, 756);
    assert.equal(res.startingState, "two-slot-6.18");
    assert.equal(res.stockRestoreSuitability.suitable, false);
    assert.equal(res.stockRestoreSuitability.status, "not-stock-restore-set");
    assert.equal(res.stockRestoreSuitability.twoSlotSpan.spansTwoSlots, true);
    assert.equal(res.stockRestoreSuitability.twoSlotSpan.validCrc, true);

    // Even when mtd0 and mtd3 match known digests, two-slot 6.18 is never labeled a stock restore set.
    const matched = evaluateStockRestoreSuitability({
      backupDir: res.backupDir,
      osrelease: "6.18.65-harmony-k6s2",
      captureVerified: true,
      partitionsMatchesStock: true,
      mtd0Sha256: sha256(fixture.parts[0]),
      mtd3Sha256: sha256(fixture.parts[3]),
      knownMtd0Sha256: [sha256(fixture.parts[0])],
      knownMtd3Sha256: [sha256(fixture.parts[3])],
    });
    assert.equal(matched.stockRestoreSuitability.suitable, false);
    assert.equal(matched.stockRestoreSuitability.status, "not-stock-restore-set");

    // Spoofed osrelease=2.6.31 with two-slot mtd1+mtd2 still fails stock restore suitability.
    const spoofed = evaluateStockRestoreSuitability({
      backupDir: res.backupDir,
      osrelease: "2.6.31-g89d565c",
      captureVerified: true,
      partitionsMatchesStock: true,
      mtd0Sha256: sha256(fixture.parts[0]),
      mtd3Sha256: sha256(fixture.parts[3]),
      knownMtd0Sha256: [sha256(fixture.parts[0])],
      knownMtd3Sha256: [sha256(fixture.parts[3])],
    });
    assert.equal(spoofed.startingState, "two-slot-6.18");
    assert.equal(spoofed.stockRestoreSuitability.suitable, false);
    assert.equal(spoofed.stockRestoreSuitability.status, "not-stock-restore-set");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("bad geometry, unsupported memory, missing memory, and read-only flags block capture", async () => {
  const dir = tmp();
  try {
    const fixture = makeStockFixture();
    const layoutRMtd = [
      "dev:    size   erasesize  name",
      'mtd0: 00010000 00010000 "u-boot"',
      'mtd1: 000f0000 00010000 "loader"',
      'mtd2: 001b0000 00010000 "recovery"',
      'mtd3: 00310000 00010000 "root"',
      'mtd4: 00590000 00010000 "data"',
      'mtd5: 004a0000 00010000 "store"',
      'mtd6: 00010000 00010000 "mfg"',
    ].join("\n");

    const cases = [
      ["Layout R map", { procMtd: layoutRMtd }, "unsupported"],
      ["short flash", { procMtd: STOCK_PROC_MTD.replace('00500000 00010000 "cache"', '00400000 00010000 "cache"') }, "unsupported"],
      ["32 MiB RAM", { memTotalKb: 32768 }, "unsupported"],
      ["missing MemTotal", { memTotalKb: null }, "indeterminate"],
      ["read-only mtd1", { flags: { mtd1: "0x800", mtd5: "0xc00" } }, "unsupported"],
      ["read-only mtd5", { flags: { mtd1: "0xc00", mtd5: "0x800" } }, "unsupported"],
    ];
    for (const [label, opts, wantStatus] of cases) {
      const transport = makeFakeTransport(fixture, opts);
      const res = await captureBackup({ transport, baseDir: dir });
      assert.equal(res.ok, false, label);
      assert.equal(res.captureVerified, false, label);
      assert.equal(res.backupDir, null, label);
      assert.equal(res.preflight.status, wantStatus, label);
      assert.equal(transport.commands.length, 1, `${label} must stop after preflight`);
      assertReadOnlyCommands(transport.commands);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("missing verification capability, changed data, truncation, disconnect, and incomplete /data tar never claim verification", async () => {
  const dir = tmp();
  try {
    const fixture = makeStockFixture();

    // Missing both sha256sum and md5sum.
    {
      const t = makeFakeTransport(fixture, { hasSha256: false, hasMd5: false });
      const res = await captureBackup({ transport: t, baseDir: dir, now: new Date("2026-12-21T00:00:00Z") });
      assert.equal(res.captureVerified, false);
      assert.equal(fs.existsSync(path.join(res.backupDir, "SHA256SUMS.txt")), false);
      assert.match(res.limitations.join(" "), /Neither sha256sum nor md5sum/);
      assert.equal(verifyLocalBackup(res.backupDir).verified, false);
    }

    // mtd4 changes during capture (before != after).
    {
      const t = makeFakeTransport(fixture, {}, {
        onHash({ idx, alg, count, dev, data }) {
          if (idx === 4 && count === 2) {
            const mutated = Buffer.from(data);
            mutated[10] ^= 0x01;
            const d = alg === "sha256" ? sha256(mutated) : md5(mutated);
            return { stdout: Buffer.from(`${d}  ${dev}\n`), stderr: "" };
          }
          return null;
        },
      });
      const res = await captureBackup({ transport: t, baseDir: dir, now: new Date("2026-12-21T00:00:00Z") });
      assert.equal(res.captureVerified, false);
      assert.equal(res.manifest.partitions[4].changedDuringCapture, true);
      assert.equal(fs.existsSync(path.join(res.backupDir, "SHA256SUMS.txt")), false);
    }

    // Truncated mtd3 stream.
    {
      const t = makeFakeTransport(fixture, {}, {
        onStreamPart({ idx, data }) {
          return idx === 3 ? { data: data.subarray(0, data.length - 1024) } : null;
        },
      });
      const res = await captureBackup({ transport: t, baseDir: dir, now: new Date("2026-12-21T00:00:00Z") });
      assert.equal(res.captureVerified, false);
      assert.match(res.manifest.partitions[3].reason, /Length mismatch/);
      assert.equal(fs.existsSync(path.join(res.backupDir, "SHA256SUMS.txt")), false);
    }

    // Disconnect mid-stream on mtd4 stops remaining transfers.
    {
      const t = makeFakeTransport(fixture, {}, {
        onStreamPart({ idx }) {
          return idx === 4 ? { error: "Connection reset by peer", partial: Buffer.alloc(1024, 0x11) } : null;
        },
      });
      const res = await captureBackup({ transport: t, baseDir: dir, now: new Date("2026-12-21T00:00:00Z") });
      assert.equal(res.captureVerified, false);
      assert.match(res.manifest.partitions[4].reason, /Connection reset/);
      assert.match(res.manifest.dataBackup.reason, /Skipped after an earlier stream failure/);
      assert.equal(fs.existsSync(path.join(res.backupDir, "SHA256SUMS.txt")), false);
    }

    // tar missing, tar truncated, tar non-zero exit, and /data changed during capture.
    for (const [label, pre, hooks, pattern] of [
      ["tar missing", { hasTar: false }, {}, /tar is unavailable/],
      ["tar truncated", {}, { onStreamTar: ({ data }) => ({ data: data.subarray(0, data.length - 1024) }) }, /end-of-archive|Truncated|incomplete/i],
      ["tar stderr warning", {}, { onStreamTar: () => ({ stderr: "tar: can't open file\n" }) }, /warnings\/errors/],
      ["tar remote exit 1", {}, { onTarHash: ({ alg, data }) => ({ stdout: Buffer.from(`${alg === "sha256" ? sha256(data) : md5(data)}  -\n`), stderr: "@@TAR_EXIT=1@@\n" }) }, /remote verification/],
      ["tar changed", {}, { onTarHash: ({ alg }) => ({ stdout: Buffer.from(`${"0".repeat(alg === "sha256" ? 64 : 32)}  -\n`), stderr: "@@TAR_EXIT=0@@\n" }) }, /changed or tar output differed/],
    ]) {
      const t = makeFakeTransport(fixture, pre, hooks);
      const res = await captureBackup({ transport: t, baseDir: dir, now: new Date("2026-12-21T00:00:00Z") });
      assert.equal(res.captureVerified, false, label);
      assert.equal(res.manifest.dataBackup.verified, false, label);
      assert.match(res.manifest.dataBackup.reason, pattern, label);
      assert.equal(fs.existsSync(path.join(res.backupDir, "SHA256SUMS.txt")), false, label);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("local tampering is caught and retry never overwrites an earlier backup folder", async () => {
  const dir = tmp();
  try {
    const fixture = makeStockFixture();
    const when = new Date("2026-12-21T12:00:00Z");
    const first = await captureBackup({ transport: makeFakeTransport(fixture), baseDir: dir, now: when });
    assert.equal(first.captureVerified, true);
    const firstManifestBefore = fs.readFileSync(path.join(first.backupDir, "manifest.json"));
    const firstMtd3Stat = fs.statSync(path.join(first.backupDir, "mtd3.bin"));

    // Retry on the same day creates a sibling folder and leaves the original untouched.
    const second = await captureBackup({ transport: makeFakeTransport(fixture), baseDir: dir, now: when });
    assert.notEqual(second.backupDir, first.backupDir);
    assert.match(path.basename(first.backupDir), /^harmony-backup-2026-12-21$/);
    assert.match(path.basename(second.backupDir), /^harmony-backup-2026-12-21-2$/);
    assert.deepEqual(fs.readFileSync(path.join(first.backupDir, "manifest.json")), firstManifestBefore);
    assert.equal(fs.statSync(path.join(first.backupDir, "mtd3.bin")).mtimeMs, firstMtd3Stat.mtimeMs);

    // Failed third attempt still allocates a fresh folder and leaves first two intact.
    const third = await captureBackup({ transport: makeFakeTransport(fixture, { hasSha256: false, hasMd5: false }), baseDir: dir, now: when });
    assert.match(path.basename(third.backupDir), /^harmony-backup-2026-12-21-3$/);
    assert.equal(third.captureVerified, false);
    assert.equal(verifyLocalBackup(first.backupDir).verified, true);
    assert.equal(verifyLocalBackup(second.backupDir).verified, true);

    // Flip one byte in mtd3.bin on the second copy.
    const tamperedMtd3 = path.join(second.backupDir, "mtd3.bin");
    const buf = fs.readFileSync(tamperedMtd3);
    buf[500] ^= 0x01;
    fs.writeFileSync(tamperedMtd3, buf);
    assert.equal(verifyLocalBackup(second.backupDir).verified, false);
    assert.equal(verifyLocalBackup(first.backupDir).verified, true);

    // Tamper manifest.json to falsely claim stock-restore-candidate on a two-slot backup.
    const twoSlot = await captureBackup({ transport: makeFakeTransport(makeTwoSlotFixture(fixture)), baseDir: dir, now: when });
    const mPath = path.join(twoSlot.backupDir, "manifest.json");
    const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
    m.startingState = "stock-2.6.31";
    m.stockRestoreSuitability.suitable = true;
    m.stockRestoreSuitability.status = "stock-restore-candidate";
    fs.writeFileSync(mPath, JSON.stringify(m, null, 2));
    const check = verifyLocalBackup(twoSlot.backupDir);
    assert.equal(check.verified, false);
    assert.match(check.errors.join(" "), /does not match the saved files/);

    // Replace mtd0.bin with a symlink.
    const symPath = path.join(first.backupDir, "mtd0.bin");
    const realCopy = path.join(dir, "real-mtd0.bin");
    fs.renameSync(symPath, realCopy);
    fs.symlinkSync(realCopy, symPath);
    assert.equal(verifyLocalBackup(first.backupDir).verified, false);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("persisted mtd4 change after its second remote hash and before /data tar fails verification", async () => {
  const dir = tmp();
  try {
    const when = new Date("2026-12-21T12:00:00Z");

    // One stable v1 -> v2 transition after mtd4's 2nd remote hash and before the first /data tar.
    {
      const fixture = makeStockFixture();
      const v1Mtd4Digest = sha256(fixture.parts[4]);
      const v2Mtd4 = makeSyntheticJffs2(STOCK_PARTITIONS[4].size, 0x42);
      const v2Mtd4Digest = sha256(v2Mtd4);
      const v2Tar = makeSyntheticTar([
        { name: "./", body: Buffer.alloc(0), typeflag: "5" },
        { name: "./codex/test.conf", body: Buffer.from("setting=v2\n"), typeflag: "0" },
      ]);
      const t = makeFakeTransport(fixture, {}, {
        onHash({ idx, count, dev, data }) {
          if (idx === 4 && count === 2) {
            const d = sha256(data);
            fixture.parts[4] = v2Mtd4;
            fixture.tar = v2Tar;
            return { stdout: Buffer.from(`${d}  ${dev}\n`, "utf8"), stderr: "" };
          }
          return null;
        },
      });
      const res = await captureBackup({ transport: t, baseDir: dir, now: when });
      assertReadOnlyCommands(t.commands);
      const mtd4 = res.manifest.partitions[4];
      assert.equal(res.captureVerified, false);
      assert.equal(res.manifest.atomicSnapshot, false);
      assert.equal(mtd4.verified, false);
      assert.equal(mtd4.changedDuringCapture, true);
      assert.equal(mtd4.remoteBefore, v1Mtd4Digest);
      assert.equal(mtd4.remoteAfter, v1Mtd4Digest);
      assert.equal(mtd4.remoteAfterData, v2Mtd4Digest);
      assert.match(res.manifest.limitations.join(" "), /mtd4 changed during capture/);
      assert.equal(fs.existsSync(path.join(res.backupDir, "SHA256SUMS.txt")), false);
      assert.equal(fs.existsSync(path.join(res.backupDir, "MD5_LOCAL.txt")), false);
      assert.equal(verifyLocalBackup(res.backupDir).verified, false);
      const tarHashIdx = t.commands.findIndex((c) => c.startsWith("{ tar -cf - -C /data ."));
      const mtd4HashIndices = t.commands.map((c, i) => (c === "sha256sum /dev/mtd4ro" ? i : -1)).filter((i) => i >= 0);
      assert.equal(mtd4HashIndices.length, 3);
      assert.ok(tarHashIdx >= 0 && mtd4HashIndices[2] > tarHashIdx);
    }

    // Unchanged control verifies, records remoteAfterData, and rejects tampering/removal.
    {
      const fixture = makeStockFixture();
      const t = makeFakeTransport(fixture);
      const res = await captureBackup({ transport: t, baseDir: dir, now: when });
      assertReadOnlyCommands(t.commands);
      const mtd4 = res.manifest.partitions[4];
      assert.equal(res.captureVerified, true);
      assert.equal(mtd4.changedDuringCapture, false);
      assert.equal(mtd4.remoteAfterData, mtd4.remoteBefore);
      assert.equal(mtd4.remoteAfterData, mtd4.localSha256);
      assert.equal(fs.existsSync(path.join(res.backupDir, "SHA256SUMS.txt")), true);
      assert.equal(fs.existsSync(path.join(res.backupDir, "MD5_LOCAL.txt")), true);
      assert.equal(verifyLocalBackup(res.backupDir).verified, true);

      const mPath = path.join(res.backupDir, "manifest.json");
      const orig = fs.readFileSync(mPath, "utf8");
      const tampered = JSON.parse(orig);
      tampered.partitions[4].remoteAfterData = "0".repeat(64);
      fs.writeFileSync(mPath, JSON.stringify(tampered, null, 2));
      assert.equal(verifyLocalBackup(res.backupDir).verified, false);

      const removed = JSON.parse(orig);
      delete removed.partitions[4].remoteAfterData;
      fs.writeFileSync(mPath, JSON.stringify(removed, null, 2));
      assert.equal(verifyLocalBackup(res.backupDir).verified, false);

      fs.writeFileSync(mPath, orig);
      assert.equal(verifyLocalBackup(res.backupDir).verified, true);
    }

    // Missing/unparseable final mtd4 hash marks mtd4 unverified without setting changedDuringCapture.
    {
      const fixture = makeStockFixture();
      const t = makeFakeTransport(fixture, {}, {
        onHash({ idx, count }) {
          if (idx === 4 && count === 3) return { stdout: Buffer.from("garbage\n", "utf8"), stderr: "" };
          return null;
        },
      });
      const res = await captureBackup({ transport: t, baseDir: dir, now: when });
      assertReadOnlyCommands(t.commands);
      const mtd4 = res.manifest.partitions[4];
      assert.equal(res.captureVerified, false);
      assert.equal(mtd4.verified, false);
      assert.equal(mtd4.changedDuringCapture, false);
      assert.equal(mtd4.remoteAfterData, null);
      assert.match(res.manifest.limitations.join(" "), /Final remote sha256 check for mtd4/);
      assert.equal(fs.existsSync(path.join(res.backupDir, "SHA256SUMS.txt")), false);
      assert.equal(fs.existsSync(path.join(res.backupDir, "MD5_LOCAL.txt")), false);
      assert.equal(verifyLocalBackup(res.backupDir).verified, false);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("mtd4 and /data are read last and back to back, once the hub's periodic write has landed", async () => {
  const dir = tmp();
  try {
    const devs = STOCK_PARTITIONS.map((p) => p.dev);
    const mtimes = [1000, 1000, 1120, 1120];
    const t = makeFakeTransport(makeStockFixture(), {}, { onStat: () => mtimes.shift() });
    const res = await captureBackup({ transport: t, baseDir: dir, quietGatePollMs: 1 });
    assertReadOnlyCommands(t.commands);
    const trio = (dev) => [`sha256sum /dev/${dev}ro`, `cat /dev/${dev}ro`, `sha256sum /dev/${dev}ro`];
    assert.deepEqual(t.commands.slice(1), [
      ...["mtd0", "mtd1", "mtd2", "mtd3", "mtd5", "mtd6"].flatMap(trio),
      ...Array(4).fill("stat -c %Y /data/dailydigest/DailyDigest.json"),
      ...trio("mtd4"),
      "tar -cf - -C /data .",
      '{ tar -cf - -C /data . ; echo "@@TAR_EXIT=$?@@" >&2; } | sha256sum',
      "sha256sum /dev/mtd4ro",
    ]);
    assert.deepEqual(res.manifest.partitions.map((p) => p.dev), devs);
    assert.equal(res.captureVerified, true);
    assert.doesNotMatch(res.limitations.join(" "), /DailyDigest/);
    assert.equal(verifyLocalBackup(res.backupDir).verified, true);

    // A transfer that fails before mtd4 ends the capture there: nothing is waited for.
    const cut = makeFakeTransport(makeStockFixture(), {}, {
      onStat: () => 1000,
      onStreamPart: ({ idx }) => (idx === 3 ? { error: "Connection reset by peer" } : null),
    });
    const partial = await captureBackup({ transport: cut, baseDir: dir });
    assert.equal(cut.commands.at(-1), "cat /dev/mtd3ro");
    assert.deepEqual(partial.manifest.partitions.map((p) => p.dev), devs);
    for (const { reason } of [...partial.manifest.partitions.slice(4), partial.manifest.dataBackup]) assert.match(reason, /Skipped after an earlier stream failure/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a periodic write that can't be waited for is noted, and the backup goes ahead", async () => {
  const dir = tmp();
  try {
    let asked = 0;
    for (const [label, onStat, options, note] of [
      ["stat fails", () => { throw new BackupError("No such file or directory"); }, {}, /DailyDigest\.json write: No such file or directory/],
      ["not a time", () => "stat: unknown", {}, /modification time was unreadable/],
      ["no output", () => "", {}, /modification time was unreadable/],
      ["never written", () => 1000, { quietGateMs: 20 }, /no write was seen within 0\.02 s/],
      ["never finished", () => ++asked, { quietGateMs: 20 }, /no write was seen within 0\.02 s/],
      ["turned off", () => 1000, { quietGateMs: 0 }, null],
    ]) {
      const t = makeFakeTransport(makeStockFixture(), {}, { onStat });
      const res = await captureBackup({ transport: t, baseDir: dir, quietGatePollMs: 1, ...options });
      assertReadOnlyCommands(t.commands);
      assert.equal(res.captureVerified, true, label);
      assert.equal(verifyLocalBackup(res.backupDir).verified, true, label);
      assert.equal(t.commands.some((c) => GATE_COMMAND.test(c)), Boolean(note), label);
      if (note) assert.match(res.manifest.limitations.join(" "), note, label);
      else assert.doesNotMatch(res.manifest.limitations.join(" "), /DailyDigest/, label);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("anything else that changes mtd4 while it is read still spoils the backup, after the wait or without it", async () => {
  const dir = tmp();
  try {
    for (const quietGateMs of [undefined, 0]) {
      const mtimes = [1000, 1120, 1120];
      const t = makeFakeTransport(makeStockFixture(), {}, {
        onStat: () => mtimes.shift(),
        onHash: ({ idx, count, data }) => { if (idx === 4 && count === 2) data[4096] ^= 1; },
      });
      const res = await captureBackup({ transport: t, baseDir: dir, quietGateMs, quietGatePollMs: 1 });
      assert.equal(mtimes.length, quietGateMs === 0 ? 3 : 0);
      assert.equal(res.captureVerified, false);
      assert.equal(res.manifest.partitions[4].changedDuringCapture, true);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

/**
 * A hub that takes as long as a real one did, on a clock of its own (`now`, in seconds), and whose engine rewrites
 * DailyDigest.json every 120 s of it, first at `write`.
 */
function makePeriodicHub(write) {
  const fixture = makeStockFixture();
  const hub = { fixture, now: 0, written: 0 };
  const read = [1.8, 4.3, 4.9, 15.5, 11.6, 11.6, 0.9]; // one hash or transfer of mtd0 to mtd6
  const t = makeFakeTransport(fixture, {}, { onStat: () => hub.written });
  const after = (run) => (command, ...rest) => {
    hub.now += read[/ \/dev\/mtd(\d)/.exec(command)?.[1]] ?? 3;
    for (; hub.now >= write; write += 120) {
      hub.written = write;
      fixture.parts[4].writeUInt32BE(write, 4096);
      fixture.tar = makeSyntheticTar([{ name: "./dailydigest/DailyDigest.json", body: Buffer.from(`${write}\n`) }]);
    }
    return run(command, ...rest);
  };
  return Object.assign(hub, { transport: { exec: after(t.exec), streamToFile: after(t.streamToFile) } });
}

test("a hub that rewrites DailyDigest.json every 120 s is backed up at the first try, with time to spare", async () => {
  const dir = tmp();
  try {
    for (const write of [15, 45, 75, 105]) {
      const hub = makePeriodicHub(write);
      const res = await captureBackup({ transport: hub.transport, baseDir: dir, quietGatePollMs: 1 });
      assert.equal(res.captureVerified, true, `${write}`);
      assert.equal(verifyLocalBackup(res.backupDir).verified, true, `${write}`);
      // The migrator needs about 30 s more, to build its images and hash mtd4 again, before the next write.
      assert.ok(hub.written + 120 - hub.now > 30, `${write}: ${hub.written + 120 - hub.now} s left`);
    }

    // The same hub without the wait: the write lands while mtd4 is read.
    const res = await captureBackup({ transport: makePeriodicHub(15).transport, baseDir: dir, quietGateMs: 0 });
    assert.equal(res.captureVerified, false);
    assert.equal(res.manifest.partitions[4].changedDuringCapture, true);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

async function withWindowsFakeSsh(dir, bodyLines, fn) {
  const preload = path.join(fs.realpathSync(os.tmpdir()), `layout-r-fake-ssh-${process.pid}-${Date.now()}.cjs`);
  const prevNodeOptions = process.env.NODE_OPTIONS;
  try {
    fs.writeFileSync(preload, [
      "'use strict';",
      "const fs = require('node:fs');",
      "const args = [...process.execArgv, ...process.argv.slice(1)];",
      "if (!args.some((a) => /^root@/.test(a))) return;",
      "const cmd = args[args.length - 1] || '';",
      ...bodyLines,
    ].join("\n") + "\n");
    process.env.NODE_OPTIONS = `--require=${preload}`;
    const sshPath = path.join(dir, "fake-ssh.exe");
    try {
      fs.linkSync(process.execPath, sshPath);
    } catch {
      fs.copyFileSync(process.execPath, sshPath);
    }
    return await fn(sshPath);
  } finally {
    if (prevNodeOptions === undefined) delete process.env.NODE_OPTIONS;
    else process.env.NODE_OPTIONS = prevNodeOptions;
    fs.rmSync(preload, { force: true });
  }
}

test("real spawn via fake-ssh preserves raw binary bytes and SSH host identity options", async () => {
  const dir = tmp();
  try {
    const keyPath = writeKey(dir);
    const knownHosts = path.join(dir, "known_hosts");
    const argsLog = path.join(dir, "ssh-args.log");
    const cmdLog = path.join(dir, "ssh-cmds.log");
    const binSrc = path.join(dir, "binary.bin");
    const raw = Buffer.from([0x00, 0x01, 0x7f, 0x80, 0xc0, 0xaf, 0xfe, 0xff, 0x0a, 0x0d, 0x00, 0xff]);
    fs.writeFileSync(binSrc, raw);

    async function runChecks(sshPath) {
      const ssh = createBinarySsh({ host: "127.0.0.1", keyPath, sshPath, knownHosts });
      const outPath = path.join(dir, "out.bin");
      const streamed = await ssh.streamToFile("cat /dev/mtd0ro", outPath);
      assert.deepEqual(fs.readFileSync(outPath), raw);
      assert.equal(streamed.bytes, raw.length);
      assert.equal(streamed.sha256, sha256(raw));
      assert.equal(streamed.md5, md5(raw));

      const args = fs.readFileSync(argsLog, "utf8").split(/\r?\n/).filter(Boolean);
      assert.ok(args.includes("-p"));
      assert.ok(args.includes("22"));
      assert.ok(args.includes("-i"));
      assert.ok(args.includes(keyPath));
      assert.ok(args.includes("IdentitiesOnly=yes"));
      assert.ok(args.includes("BatchMode=yes"));
      assert.ok(args.includes("StrictHostKeyChecking=accept-new"));
      assert.ok(args.includes(`UserKnownHostsFile=${knownHosts}`));
      assert.ok(args.includes("root@127.0.0.1"));
      assert.ok(args.includes("cat /dev/mtd0ro"));
      assert.ok(!args.some((a) => /StrictHostKeyChecking=no|\/dev\/null/i.test(a)));
      assertReadOnlyCommands(fs.readFileSync(cmdLog, "utf8").split(/\r?\n/).filter(Boolean));

      await assert.rejects(
        () => ssh.exec("host-changed"),
        /SSH host identity changed/,
      );
      assert.throws(() => createBinarySsh({ host: "-oProxyCommand=x", keyPath, sshPath }), BackupError);
    }

    if (win) {
      await withWindowsFakeSsh(dir, [
        `fs.writeFileSync(${JSON.stringify(argsLog)}, args.join("\\n") + "\\n");`,
        `fs.appendFileSync(${JSON.stringify(cmdLog)}, cmd + "\\n");`,
        `if (cmd === "cat /dev/mtd0ro") { fs.writeSync(1, fs.readFileSync(${JSON.stringify(binSrc)})); process.exit(0); }`,
        'if (cmd === "host-changed") { fs.writeSync(2, "REMOTE HOST IDENTIFICATION HAS CHANGED!\\n"); process.exit(255); }',
        "process.exit(2);",
      ], runChecks);
    } else {
      const sshPath = path.join(dir, "fake-ssh");
      fs.writeFileSync(sshPath, [
        "#!/bin/sh",
        `printf '%s\\n' "$@" > "${argsLog}"`,
        "shift $(( $# - 1 ))",
        `printf '%s\\n' "$1" >> "${cmdLog}"`,
        'case "$1" in',
        `  "cat /dev/mtd0ro") cat "${binSrc}" ;;`,
        '  "host-changed") echo "REMOTE HOST IDENTIFICATION HAS CHANGED!" >&2; exit 255 ;;',
        "  *) exit 2 ;;",
        "esac",
      ].join("\n"), { mode: 0o755 });
      await runChecks(sshPath);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("runPreflight works end-to-end through fake-ssh helper script", async () => {
  const dir = tmp();
  try {
    const keyPath = writeKey(dir);
    const cmdLog = path.join(dir, "cmds.log");
    const prePath = path.join(dir, "preflight.txt");
    fs.writeFileSync(prePath, buildPreflightText({ osrelease: "2.6.31-g89d565c", hasSha256: false, flags: {} }));

    async function runChecks(sshPath) {
      const pre = await runPreflight({ host: "127.0.0.1", keyPath, sshPath });
      assert.equal(pre.status, "indeterminate");
      assert.equal(pre.canCapture, true);
      assert.equal(pre.writability.status, "unknown");
      assert.equal(pre.capabilities.sha256sum, false);
      assert.equal(pre.capabilities.md5sum, true);
      assertReadOnlyCommands(fs.readFileSync(cmdLog, "utf8").split(/\r?\n/).filter(Boolean));
    }

    if (win) {
      await withWindowsFakeSsh(dir, [
        `fs.appendFileSync(${JSON.stringify(cmdLog)}, cmd + "\\n");`,
        `if (cmd.startsWith("echo")) { fs.writeSync(1, fs.readFileSync(${JSON.stringify(prePath)})); process.exit(0); }`,
        "process.exit(1);",
      ], runChecks);
    } else {
      const sshPath = path.join(dir, "fake-ssh");
      writeFakeSshScript(sshPath, [
        `  echo*) cat "${prePath}" ;;`,
        "  *) exit 1 ;;",
      ], { log: cmdLog });
      await runChecks(sshPath);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a one-slot 6.18 loader or a broken two-slot span is not labeled two-slot-6.18", async () => {
  const dir = tmp();
  try {
    const osrelease = "6.18.65-harmony-k6s2";
    const oneSlot = makeStockFixture();
    oneSlot.parts[1] = makeSyntheticUimage({ name: "Linux-6.18.65-loader", loadAddr: 0x80060000, payloadLen: 512 });
    const badSpan = makeTwoSlotFixture();
    badSpan.parts[2] = Buffer.from(badSpan.parts[2]);
    badSpan.parts[2][0] ^= 0x01;
    for (const [label, fixture, spans] of [["one-slot loader", oneSlot, false], ["bad CRC", badSpan, true]]) {
      const res = await captureBackup({ transport: makeFakeTransport(fixture, { osrelease }), baseDir: dir });
      assert.equal(res.captureVerified, true, label);
      assert.equal(res.stockRestoreSuitability.twoSlotSpan.spansTwoSlots, spans, label);
      assert.equal(res.startingState, "indeterminate", label);
      assert.equal(res.stockRestoreSuitability.status, "not-stock-restore-set", label);
      assert.equal(verifyLocalBackup(res.backupDir).ok, true, label);
    }
    // Refused before mtd1 is read: the kernel version alone does not say two-slot.
    const refused = await captureBackup({ transport: makeFakeTransport(oneSlot, { osrelease, memTotalKb: 32768 }), baseDir: dir });
    assert.equal(refused.startingState, "indeterminate");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

/**
 * A 2.6.31 hub: the module's own command strings run under /bin/sh with only
 * stock BusyBox 1.13.4 applets on PATH and the hub's paths moved under `dir`.
 * `busybox` stands in for 3.0's BusyBox. The stand-ins answer as on a real
 * hub: the root union hides /mnt/data, so df prints its table and exits 1, and
 * busybox-extra's tar skips long names with only a warning.
 */
function makeStockHub(dir, fixture, { busyboxExtra = false } = {}) {
  const root = path.join(dir, "hub");
  const bin = path.join(dir, "stock-bin");
  const applets = path.join(dir, "applets.cjs");
  const busybox = path.join(dir, "busybox");
  const log = path.join(dir, "hub.log");
  const sshPath = path.join(dir, "fake-ssh");
  const put = (name, body) => {
    fs.mkdirSync(path.dirname(path.join(root, name)), { recursive: true });
    fs.writeFileSync(path.join(root, name), body);
  };
  put("proc/sys/kernel/osrelease", "2.6.31-g89d565c\n");
  put("proc/meminfo", "MemTotal: 62524 kB\nMemFree: 25592 kB\n");
  put("proc/mtd", `${STOCK_PROC_MTD}\n`);
  put("proc/self/mounts", [
    "rootfs / rootfs rw 0 0",
    "/dev/mtdblock5 /cache jffs2 rw,relatime 0 0",
    "/dev/mtdblock4 /mnt/data jffs2 rw,relatime 0 0",
    "none / unionfs rw,relatime,dirs=/mnt/data=rw:/mnt/root=ro 0 0",
    "tmpfs /var/volatile tmpfs rw,relatime 0 0",
    "",
  ].join("\n"));
  fixture.parts.forEach((part, i) => {
    put(`dev/mtd${i}`, part);
    put(`sys/class/mtd/mtd${i}/flags`, "0xc00\n");
  });
  put("data.tar", fixture.tar);
  fs.mkdirSync(path.join(root, "var/volatile"), { recursive: true });

  fs.writeFileSync(applets, `
    const fs = require("node:fs");
    const root = ${JSON.stringify(root)};
    const [build, applet, ...args] = process.argv.slice(2);
    if (applet === "sha256sum" || applet === "md5sum") {
      const body = fs.readFileSync(args[0] ? root + args[0] : 0);
      console.log(require("node:crypto").createHash(applet.slice(0, -3)).update(body).digest("hex") + "  " + (args[0] || "-"));
    } else if (applet === "tar") {
      if (args[1] === "-") process.stdout.write(fs.readFileSync(root + "/data.tar"));
      if (build === "2.x" && fs.existsSync(root + "/long-names")) console.error("tar: names longer than 100 chars not supported");
    } else if (applet === "df") {
      console.log("Filesystem 1K-blocks Used Available Use% Mounted on\\nrootfs 5120 3652 1468 71% /");
      if (args.at(-1) !== "/") {
        console.log("/dev/mtdblock5 5120 780 4340 15% /cache");
        console.error("df: /mnt/data: No such file or directory");
        process.exitCode = 1;
      }
    } else process.exitCode = 127;
  `);
  const script = (args) => `#!/bin/sh\nexec "${process.execPath}" "${applets}" ${args}"$@"\n`;
  fs.writeFileSync(busybox, script("3.0 "), { mode: 0o755 });
  fs.mkdirSync(bin);
  for (const name of ["cat", "chmod", "rm"]) fs.symlinkSync(`/bin/${name}`, path.join(bin, name));
  fs.writeFileSync(path.join(bin, "md5sum"), script("stock md5sum "), { mode: 0o755 });
  fs.mkdirSync(path.join(root, "data/codex/bin"), { recursive: true });
  if (busyboxExtra) fs.writeFileSync(path.join(root, "data/codex/bin/busybox-extra"), script("2.x "), { mode: 0o755 });

  const moved = ["/proc/", "/etc/version", "/sys/class/", "/data/codex/", "/var/volatile/"].map((p) => `-e 's#${p}#${root}&#g'`).join(" ");
  writeFakeSshScript(sshPath, [
    `  *) cmd=$(printf '%s' "$cmd" | sed ${moved} -e 's#\\[ -c /dev/#[ -e ${root}/dev/#g' -e 's#^cat /dev/#cat ${root}/dev/#')`,
    `     PATH="${bin}" exec /bin/sh -c "$cmd" ;;`,
  ], { log });
  return {
    busybox,
    put,
    ssh: { host: "127.0.0.1", keyPath: writeKey(dir), sshPath },
    commands: () => fs.readFileSync(log, "utf8").split("\n").filter(Boolean),
    ramFiles: () => fs.readdirSync(path.join(root, "var/volatile")),
  };
}

test("a 2.6.31 hub with only stock applets on PATH is backed up through busybox-extra", { skip: win }, async () => {
  const dir = tmp();
  try {
    const fixture = makeStockFixture();
    const hub = makeStockHub(dir, fixture, { busyboxExtra: true });
    // Logitech's bytes can't be in the repo: report the documented stock digests for mtd0 and mtd3.
    const ssh = createBinarySsh(hub.ssh);
    const asStock = (text) => text
      .replace(sha256(fixture.parts[0]), KNOWN_MTD0_SHA256[0])
      .replace(sha256(fixture.parts[3]), KNOWN_MTD3_SHA256[0]);
    const transport = {
      async exec(...args) {
        const res = await ssh.exec(...args);
        return { ...res, stdout: Buffer.from(asStock(res.stdout.toString("utf8"))) };
      },
      async streamToFile(...args) {
        const res = await ssh.streamToFile(...args);
        return { ...res, sha256: asStock(res.sha256) };
      },
    };
    const res = await captureBackup({ transport, baseDir: dir, busyboxPath: hub.busybox });
    assert.equal(res.captureVerified, true);
    assert.equal(res.ok, true);
    assert.equal(res.startingState, "stock-2.6.31");
    assert.equal(res.manifest.preflight.hubBusybox, "/data/codex/bin/busybox-extra");
    assert.equal(res.preflight.mountedFreeSpace.mtd5MountedFreeKb, 4340);

    // With a name in /data that busybox-extra's tar skips, only a supplied BusyBox will do.
    hub.put("long-names", "");
    const partial = await captureBackup({ transport, baseDir: dir });
    assert.equal(partial.captureVerified, false);
    assert.match(partial.limitations.join(" "), /cannot archive all of \/data/);
    assertReadOnlyCommands(hub.commands());
    const supplied = await runPreflight({ ...hub.ssh, busyboxPath: hub.busybox });
    assert.equal(supplied.status, "ok");
    assert.match(String(supplied.hubBusybox), /^\/var\/volatile\/busybox-/);
    assert.deepEqual(hub.ramFiles(), []);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a hub without df, sha256sum or tar runs a supplied BusyBox from RAM, then deletes it", { skip: win }, async () => {
  const dir = tmp();
  try {
    const hub = makeStockHub(dir, makeStockFixture());
    const options = { ...hub.ssh, baseDir: dir, busyboxPath: hub.busybox };
    const res = await captureBackup(options);
    const remote = res.preflight.hubBusybox;
    assert.match(String(remote), /^\/var\/volatile\/busybox-[0-9a-f]{16}$/);
    assert.equal(res.preflight.status, "ok");
    assert.equal(res.captureVerified, true);
    assert.equal(verifyLocalBackup(res.backupDir).ok, true);
    // The upload and its deletion are the only commands that write, and both stay in RAM.
    const commands = hub.commands();
    assert.equal(commands[1], `cat > ${remote} && chmod 700 ${remote}`);
    assert.equal(commands.at(-1), `rm -f ${remote}`);
    assertReadOnlyCommands([commands[0], ...commands.slice(2, -1)]);
    assert.deepEqual(hub.ramFiles(), []);

    // The migration's data builder accepts the folder as it is.
    const py = spawnSync("python3", ["-I", "-B", "-c",
      "import pathlib, sys; sys.path.insert(0, sys.argv[1]); import build_migrated_mtd4 as b; b._verify_step0_backup(pathlib.Path(sys.argv[2]), True)",
      path.join(import.meta.dirname, "../../build/kernel6-sprint1/tools"), res.backupDir], { encoding: "utf8" });
    if (py.error?.code !== "ENOENT") assert.equal(py.status, 0, py.stderr);

    // Deleted too when the capture throws, or when the supplied file does not run on the hub.
    await assert.rejects(captureBackup({ ...options, baseDir: hub.busybox }), /EEXIST/);
    assert.deepEqual(hub.ramFiles(), []);
    const broken = path.join(dir, "broken");
    fs.writeFileSync(broken, "not a BusyBox\n");
    assert.equal((await runPreflight({ ...options, busyboxPath: broken })).hubBusybox, null);
    assert.deepEqual(hub.ramFiles(), []);
    const uploads = () => hub.commands().filter((c) => c.startsWith("cat > ")).length;
    assert.equal(uploads(), 3);

    // No upload without the RAM for it, onto flash, or to a hub that can't be backed up.
    for (const [label, name, body, reason] of [
      ["low RAM", "proc/meminfo", "MemTotal: 62524 kB\nMemFree: 4096 kB\n", /not uploaded/],
      ["32 MB hub", "proc/meminfo", "MemTotal: 30036 kB\nMemFree: 25592 kB\n", /tar is unavailable/],
      ["no RAM disk", "proc/self/mounts", "rootfs / rootfs rw 0 0\n", /not uploaded/],
    ]) {
      hub.put(name, body);
      const pre = await runPreflight(options);
      assert.equal(pre.hubBusybox, null, label);
      assert.match(pre.indeterminateReasons.join(" "), reason, label);
      assert.equal(uploads(), 3, label);
      if (name === "proc/meminfo") hub.put(name, "MemTotal: 62524 kB\nMemFree: 25592 kB\n");
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("exec sends its input to the hub byte for byte", async () => {
  const dir = tmp();
  try {
    const got = path.join(dir, "got.bin");
    const sent = Buffer.alloc(200000, Buffer.from([0x00, 0x0a, 0x0d, 0x1a, 0x7f, 0x80, 0xff]));
    async function runChecks(sshPath) {
      await createBinarySsh({ host: "127.0.0.1", keyPath: writeKey(dir), sshPath }).exec("cat > got", { input: sent });
      assert.ok(fs.readFileSync(got).equals(sent));
    }
    if (win) {
      await withWindowsFakeSsh(dir, [
        "const chunks = [], buf = Buffer.alloc(65536);",
        "for (;;) { let n = 0; try { n = fs.readSync(0, buf, 0, buf.length, null); } catch {} if (!n) break; chunks.push(Buffer.from(buf.subarray(0, n))); }",
        `fs.writeFileSync(${JSON.stringify(got)}, Buffer.concat(chunks));`,
        "process.exit(0);",
      ], runChecks);
    } else {
      const sshPath = path.join(dir, "fake-ssh");
      writeFakeSshScript(sshPath, [`  *) cat > "${got}" ;;`]);
      await runChecks(sshPath);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
