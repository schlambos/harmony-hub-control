"use strict";

// Path B | T1 Step 0: read-only preflight and verified PC backup for Harmony Hub.
// Pre-write only: never writes the hub's flash, mounts filesystems, reboots,
// restores, or authorizes a migration. The only upload is a caller-supplied
// BusyBox, to hub RAM, deleted when finished.
//
// Reuses hub-update.js's SSH key discovery and default OpenSSH path, while
// keeping binary reads strictly raw Buffers/streams (never UTF-8 decoded).

const crypto = require("node:crypto");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { spawn } = require("node:child_process");
const { defaultSshPath, findHubKey } = require("./hub-update");

const TOTAL_FLASH_BYTES = 0x1000000;
const MIN_MEM_TOTAL_KB = 40000;
const MTD_WRITEABLE = 0x400;
const UIMAGE_MAGIC = 0x27051956;
const STOCK_LOAD_ADDR = 0x80002000;
const SQUASHFS_MAGIC = 0x73717368; // "hsqs" LE
const SQUASHFS_COMP_LZMA = 2;
const IH_OS_LINUX = 5;
const IH_ARCH_MIPS = 5;
const IH_TYPE_KERNEL = 2;
const IH_COMP_NONE = 0;
const IH_COMP_LZMA = 3;
const MAX_UNCOMP_KERNEL = 24n * 1024n * 1024n;
const EMPTY_SHA256 = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
const EMPTY_MD5 = "d41d8cd98f00b204e9800998ecf8427e";
const MAX_STDERR_BYTES = 64 * 1024;
const DATA_BACKUP_FILE = "data-backup.tar";
const DAILY_DIGEST = "/data/dailydigest/DailyDigest.json";
const ATOMIC_NOTICE = "Live partitions and /data were read sequentially over SSH; this is not an atomic live snapshot.";

const STOCK_PARTITIONS = Object.freeze([
  Object.freeze({ index: 0, dev: "mtd0", file: "mtd0.bin", offset: 0x000000, size: 0x010000, erasesize: 0x010000, name: "u-boot" }),
  Object.freeze({ index: 1, dev: "mtd1", file: "mtd1.bin", offset: 0x010000, size: 0x0f0000, erasesize: 0x010000, name: "kernel" }),
  Object.freeze({ index: 2, dev: "mtd2", file: "mtd2.bin", offset: 0x100000, size: 0x0f0000, erasesize: 0x010000, name: "kernel2" }),
  Object.freeze({ index: 3, dev: "mtd3", file: "mtd3.bin", offset: 0x1f0000, size: 0x400000, erasesize: 0x010000, name: "root" }),
  Object.freeze({ index: 4, dev: "mtd4", file: "mtd4.bin", offset: 0x5f0000, size: 0x500000, erasesize: 0x010000, name: "data" }),
  Object.freeze({ index: 5, dev: "mtd5", file: "mtd5.bin", offset: 0xaf0000, size: 0x500000, erasesize: 0x010000, name: "cache" }),
  Object.freeze({ index: 6, dev: "mtd6", file: "mtd6.bin", offset: 0xff0000, size: 0x010000, erasesize: 0x010000, name: "mfg" }),
]);

// Verified stock 4.15.600 reference SHA-256 digests.
const KNOWN_MTD0_SHA256 = Object.freeze([
  "a9be175ce0730171fc6cdf1a01f9b07c983d9099637cbd7a3a4d47238188115a",
]);
const KNOWN_MTD3_SHA256 = Object.freeze([
  "795dfddfccebbf04438c0d59cbf7bbd99ba2bef6e17805e418424cedb163b053",
]);

// Stock BusyBox 1.13.4 has no df, sha256sum or tar. Melodious 2.x carries them
// here, off the SSH PATH; 3.0's slim root has them on PATH.
const HUB_BUSYBOX = "/data/codex/bin/busybox-extra";
const UPLOAD_RAM_MARGIN_BYTES = 4 * 1024 * 1024; // the spare RAM hub-update.js keeps

// "$@" is the BusyBox to run the tools from, or empty for the ones on PATH.
const preflightCommand = (busybox) => [
  'echo "@@OSRELEASE@@"; cat /proc/sys/kernel/osrelease 2>/dev/null || true',
  'echo "@@VERSION@@"; cat /proc/version 2>/dev/null || true',
  'echo "@@FW_VERSION@@"; cat /etc/version 2>/dev/null || true',
  'echo "@@CMDLINE@@"; cat /proc/cmdline 2>/dev/null || true',
  'echo "@@MEMINFO@@"; cat /proc/meminfo 2>/dev/null || true',
  'echo "@@MTD@@"; cat /proc/mtd 2>/dev/null || true',
  'echo "@@MOUNTS@@"; cat /proc/self/mounts 2>/dev/null || cat /proc/mounts 2>/dev/null || true',
  'echo "@@FLAGS@@"; for i in 0 1 2 3 4 5 6; do echo "mtd$i=$(cat /sys/class/mtd/mtd$i/flags 2>/dev/null || echo UNAVAILABLE)"; done',
  'echo "@@DEVICES@@"; for i in 0 1 2 3 4 5 6; do if [ -c /dev/mtd${i}ro ]; then echo "mtd$i=/dev/mtd${i}ro"; elif [ -c /dev/mtd$i ]; then echo "mtd$i=/dev/mtd$i"; else echo "mtd$i=UNAVAILABLE"; fi; done',
  // tar must archive this /data without a word: busybox-extra's skips names of 100 characters or more
  // (Melodious's own webui-handoff backups have them) with only a warning and exit 0.
  `echo "@@TOOLS@@"; set -- '${busybox}'; if [ -x "$1" ] && "$@" df -k / >/dev/null 2>&1 && "$@" sha256sum </dev/null >/dev/null 2>&1 && "$@" md5sum </dev/null >/dev/null 2>&1 && o=$("$@" tar -cf /dev/null -C /data . 2>&1) && [ -z "$o" ]; then echo BUSYBOX; else set --; fi`,
  // The exit status is not checked: on 2.6.31 the root union hides /mnt/data, so df prints its table and exits 1.
  'echo "@@DF@@"; "$@" df -k 2>/dev/null',
  'echo "@@CAP_SHA256@@"; "$@" sha256sum </dev/null 2>/dev/null || echo UNAVAILABLE',
  'echo "@@CAP_MD5@@"; "$@" md5sum </dev/null 2>/dev/null || echo UNAVAILABLE',
  'echo "@@CAP_TAR@@"; if [ $# -gt 0 ] || (command -v tar >/dev/null 2>&1 || type tar >/dev/null 2>&1); then echo AVAILABLE; else echo UNAVAILABLE; fi',
].join("; ");

const CRC32_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let j = 0; j < 8; j++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    table[i] = c >>> 0;
  }
  return table;
})();

class BackupError extends Error {}

function crc32Update(crc, buf, start = 0, end = buf.length) {
  let c = crc >>> 0;
  for (let i = start; i < end; i++) c = CRC32_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return c >>> 0;
}

function defaultBackupBaseDir(home = os.homedir()) {
  return path.join(home, "Harmony Hub Backups");
}

function validateSshTarget({ host, port = 22, keyPath }) {
  if (typeof host !== "string" || !host || host.startsWith("-") || /[\s\0-\x1f\x7f]/.test(host)) {
    throw new BackupError("Invalid hub host.");
  }
  if (!Number.isInteger(port) || port < 1 || port > 65535) {
    throw new BackupError("Invalid SSH port.");
  }
  if (typeof keyPath !== "string" || !keyPath) {
    throw new BackupError("No hub SSH key provided.");
  }
}

function appendBounded(state, chunk) {
  if (state.bytes >= MAX_STDERR_BYTES) return;
  const take = chunk.subarray(0, MAX_STDERR_BYTES - state.bytes);
  state.chunks.push(take);
  state.bytes += take.length;
}

function formatSshError(stderrText, code, timedOut, command) {
  if (/REMOTE HOST IDENTIFICATION HAS CHANGED/i.test(stderrText)) {
    return "The hub's SSH host identity changed since the last connection; refusing to continue. Check known_hosts.";
  }
  if (timedOut) return `SSH command timed out: ${command}`;
  return stderrText.trim() || `ssh exited with ${code}`;
}

function sshArgs({ port, keyPath, knownHosts }) {
  const args = [
    "-p", String(port),
    "-i", keyPath,
    "-o", "IdentitiesOnly=yes",
    "-o", "BatchMode=yes",
    "-o", "StrictHostKeyChecking=accept-new",
    "-o", "ConnectTimeout=10",
    "-o", "ServerAliveInterval=10",
    "-o", "ServerAliveCountMax=3",
  ];
  if (knownHosts) args.push("-o", `UserKnownHostsFile=${knownHosts}`);
  return args;
}

/**
 * Binary-safe OpenSSH client matching hub-update.js's identity checks.
 * stdout is never decoded as text; streamToFile writes raw chunks directly.
 */
function createBinarySsh({ host, keyPath, port = 22, sshPath = defaultSshPath(), knownHosts = null }) {
  validateSshTarget({ host, port, keyPath });
  const base = sshArgs({ port, keyPath, knownHosts });
  const target = `root@${host}`;

  function exec(command, { input, timeoutMs = 120000 } = {}) {
    return new Promise((resolve, reject) => {
      const child = spawn(sshPath, [...base, target, command], { stdio: ["pipe", "pipe", "pipe"] });
      const outChunks = [];
      const errState = { chunks: [], bytes: 0 };
      let timedOut = false;
      const timer = setTimeout(() => { timedOut = true; child.kill("SIGKILL"); }, timeoutMs);
      child.stdout.on("data", (d) => outChunks.push(d));
      child.stderr.on("data", (d) => appendBounded(errState, d));
      child.stdin.on("error", () => {});
      child.on("error", (e) => { clearTimeout(timer); reject(new BackupError(`ssh: ${e.message}`)); });
      child.on("close", (code) => {
        clearTimeout(timer);
        const stderr = Buffer.concat(errState.chunks).toString("utf8");
        if (code === 0 && !timedOut) resolve({ stdout: Buffer.concat(outChunks), stderr });
        else reject(new BackupError(formatSshError(stderr, code, timedOut, command)));
      });
      child.stdin.end(input);
    });
  }

  function streamToFile(command, destPath, { timeoutMs = 180000 } = {}) {
    return new Promise((resolve, reject) => {
      const child = spawn(sshPath, [...base, target, command], { stdio: ["pipe", "pipe", "pipe"] });
      const ws = fs.createWriteStream(destPath, { flags: "wx", mode: 0o600 });
      const sha = crypto.createHash("sha256");
      const md5Hash = crypto.createHash("md5");
      const errState = { chunks: [], bytes: 0 };
      let bytes = 0;
      let timedOut = false;
      let streamErr = null;
      let childDone = false;
      let writeDone = false;
      let exitCode = null;
      const timer = setTimeout(() => { timedOut = true; child.kill("SIGKILL"); }, timeoutMs);

      function finish() {
        if (!childDone || !writeDone) return;
        clearTimeout(timer);
        const stderr = Buffer.concat(errState.chunks).toString("utf8");
        if (streamErr) {
          reject(new BackupError(`Failed writing ${path.basename(destPath)}: ${streamErr.message}`));
        } else if (exitCode === 0 && !timedOut) {
          resolve({ bytes, sha256: sha.digest("hex"), md5: md5Hash.digest("hex"), stderr });
        } else {
          const err = new BackupError(formatSshError(stderr, exitCode, timedOut, command));
          err.bytesWritten = bytes;
          err.stderr = stderr;
          reject(err);
        }
      }

      ws.on("error", (e) => {
        streamErr = streamErr || e;
        child.kill("SIGKILL");
        writeDone = true;
        finish();
      });
      ws.on("finish", () => {
        writeDone = true;
        finish();
      });
      child.stdout.on("data", (chunk) => {
        bytes += chunk.length;
        sha.update(chunk);
        md5Hash.update(chunk);
        if (!streamErr && !ws.write(chunk)) {
          child.stdout.pause();
          ws.once("drain", () => { if (!streamErr) child.stdout.resume(); });
        }
      });
      child.stderr.on("data", (d) => appendBounded(errState, d));
      child.stdin.on("error", () => {});
      child.on("error", (e) => {
        streamErr = streamErr || e;
        exitCode = -1;
        childDone = true;
        ws.end();
      });
      child.on("close", (code) => {
        exitCode = code;
        childDone = true;
        ws.end();
        finish();
      });
      child.stdin.end();
    });
  }

  return { exec, streamToFile };
}

function splitSections(text) {
  const sections = {};
  let current = null;
  for (const line of text.split(/\r?\n/)) {
    const m = /^@@([A-Z0-9_]+)@@$/.exec(line);
    if (m) {
      current = m[1];
      sections[current] = [];
    } else if (current) {
      sections[current].push(line);
    }
  }
  return Object.fromEntries(Object.entries(sections).map(([k, v]) => [k, v.join("\n").trim()]));
}

function parseMeminfo(text) {
  const pick = (name) => {
    const m = new RegExp(`^${name}:\\s*(\\d+)\\s*kB\\b`, "m").exec(text || "");
    return m ? Number(m[1]) : null;
  };
  const memTotalKb = pick("MemTotal");
  const memFreeKb = pick("MemFree");
  const memAvailableKb = pick("MemAvailable");
  let status = "unknown";
  let reason = "MemTotal was missing or unreadable in /proc/meminfo.";
  if (memTotalKb !== null) {
    if (memTotalKb >= MIN_MEM_TOTAL_KB) {
      status = "ok";
      reason = null;
    } else {
      status = "unsupported";
      reason = `MemTotal ${memTotalKb} kB is below the ${MIN_MEM_TOTAL_KB} kB (64 MiB hub) requirement.`;
    }
  }
  return { memTotalKb, memFreeKb, memAvailableKb, status, reason };
}

function parseProcMtd(text) {
  const lines = (text || "").split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
  const reasons = [];
  if (!lines.length) {
    return { status: "unknown", matchesStock: false, totalBytes: 0, entries: [], reasons: ["/proc/mtd was empty or unreadable."] };
  }
  const entries = [];
  let offset = 0;
  for (const line of lines) {
    if (/^dev:\s+size\s+erasesize\s+name$/i.test(line)) continue;
    const m = /^(mtd(\d+)):\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+"([^"]*)"$/.exec(line);
    if (!m) {
      reasons.push(`Unrecognized /proc/mtd line: ${line}`);
      continue;
    }
    const size = parseInt(m[3], 16);
    const erasesize = parseInt(m[4], 16);
    entries.push({ index: Number(m[2]), dev: m[1], offset, size, erasesize, name: m[5] });
    offset += size;
  }
  if (entries.length !== STOCK_PARTITIONS.length) {
    reasons.push(`Expected ${STOCK_PARTITIONS.length} stock MTD partitions, found ${entries.length}.`);
  }
  if (offset !== TOTAL_FLASH_BYTES) {
    reasons.push(`Total MTD size ${offset} bytes does not equal 16 MiB (${TOTAL_FLASH_BYTES} bytes).`);
  }
  for (let i = 0; i < STOCK_PARTITIONS.length; i++) {
    const want = STOCK_PARTITIONS[i];
    const got = entries[i];
    if (!got) continue;
    if (got.index !== want.index || got.dev !== want.dev || got.offset !== want.offset ||
        got.size !== want.size || got.erasesize !== want.erasesize || got.name !== want.name) {
      reasons.push(
        `Partition ${want.dev} mismatch: expected "${want.name}" offset=0x${want.offset.toString(16)} ` +
        `size=0x${want.size.toString(16)} erase=0x${want.erasesize.toString(16)}, got "${got.name}" ` +
        `offset=0x${got.offset.toString(16)} size=0x${got.size.toString(16)} erase=0x${got.erasesize.toString(16)}.`
      );
    }
  }
  const matchesStock = reasons.length === 0;
  return { status: matchesStock ? "ok" : "unsupported", matchesStock, totalBytes: offset, entries, reasons };
}

function parseMounts(text) {
  const entries = [];
  for (const line of (text || "").split(/\r?\n/)) {
    const trimmed = line.trim();
    if (!trimmed) continue;
    const parts = trimmed.split(/\s+/);
    if (parts.length < 4) continue;
    entries.push({ source: parts[0], mountPoint: parts[1], fsType: parts[2], options: parts[3] });
  }
  return entries;
}

function parseDf(text, mounts) {
  if (!text || /^UNAVAILABLE$/m.test(text)) {
    return { dfAvailable: false, entries: [], mtd5MountedFreeKb: null, dataMountedFreeKb: null };
  }
  const entries = [];
  let pendingFs = null;
  for (const raw of text.split(/\r?\n/)) {
    const line = raw.trim();
    if (!line || /^Filesystem\b/i.test(line)) continue;
    const full = /^(\S+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\S+)\s+(.+)$/.exec(line);
    if (full) {
      entries.push({
        filesystem: full[1],
        blocks1k: Number(full[2]),
        used1k: Number(full[3]),
        avail1k: Number(full[4]),
        usePercent: full[5],
        mountPoint: full[6],
      });
      pendingFs = null;
      continue;
    }
    const cont = /^(\d+)\s+(\d+)\s+(\d+)\s+(\S+)\s+(.+)$/.exec(line);
    if (cont && pendingFs) {
      entries.push({
        filesystem: pendingFs,
        blocks1k: Number(cont[1]),
        used1k: Number(cont[2]),
        avail1k: Number(cont[3]),
        usePercent: cont[4],
        mountPoint: cont[5],
      });
      pendingFs = null;
      continue;
    }
    if (/^\S+$/.test(line)) pendingFs = line;
    else pendingFs = null;
  }
  const freeForBlock = (blockDev) => {
    const mountPoints = new Set(mounts.filter((m) => m.source === blockDev).map((m) => m.mountPoint));
    const hit = entries.find((e) => e.filesystem === blockDev && mountPoints.has(e.mountPoint));
    return hit ? hit.avail1k : null;
  };
  return {
    dfAvailable: entries.length > 0,
    entries,
    mtd5MountedFreeKb: freeForBlock("/dev/mtdblock5"),
    dataMountedFreeKb: freeForBlock("/dev/mtdblock4"),
  };
}

function parseMtdFlags(text) {
  const flags = {};
  for (let i = 0; i <= 6; i++) flags[`mtd${i}`] = { raw: null, value: null, status: "unknown" };
  for (const line of (text || "").split(/\r?\n/)) {
    const m = /^(mtd[0-6])=(.*)$/.exec(line.trim());
    if (!m) continue;
    const raw = m[2].trim();
    if (!raw || raw === "UNAVAILABLE") continue;
    if (/^0x[0-9a-f]+$/i.test(raw) || /^\d+$/.test(raw)) {
      const value = raw.toLowerCase().startsWith("0x") ? parseInt(raw, 16) : Number(raw);
      if (Number.isSafeInteger(value) && value >= 0) {
        flags[m[1]] = { raw, value, status: (value & MTD_WRITEABLE) !== 0 ? "writable" : "read-only" };
        continue;
      }
    }
    flags[m[1]] = { raw, value: null, status: "unknown" };
  }
  const mtd1 = flags.mtd1.status;
  const mtd5 = flags.mtd5.status;
  let status = "unknown";
  if (mtd1 === "read-only" || mtd5 === "read-only") status = "read-only";
  else if (mtd1 === "writable" && mtd5 === "writable") status = "writable";
  return { status, mtd1, mtd5, flags };
}

function parseMtdDevices(text) {
  const devices = {};
  for (const line of (text || "").split(/\r?\n/)) {
    const m = /^(mtd[0-6])=(\/dev\/mtd[0-6](?:ro)?|UNAVAILABLE)$/.exec(line.trim());
    if (m) devices[m[1]] = m[2] === "UNAVAILABLE" ? null : m[2];
  }
  return devices;
}

function parseRemoteDigest(text, alg, expectedTarget) {
  const len = alg === "sha256" ? 64 : 32;
  const lines = (text || "").split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
  if (lines.length !== 1) return null;
  const m = new RegExp(`^([0-9a-f]{${len}})\\s+(.+)$`).exec(lines[0]);
  if (!m) return null;
  const target = m[2].trim();
  if (expectedTarget !== null && target !== expectedTarget && target !== "-") return null;
  return m[1];
}

function parseTarExitStderr(stderr) {
  const lines = (stderr || "").split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
  let exitCode = null;
  const warnings = [];
  for (const line of lines) {
    const m = /^@@TAR_EXIT=(\d+)@@$/.exec(line);
    if (m) exitCode = Number(m[1]);
    else warnings.push(line);
  }
  return { exitCode, warnings };
}

function parseAsciiZ(buf) {
  const end = buf.indexOf(0);
  return buf.subarray(0, end >= 0 ? end : buf.length).toString("latin1");
}

function parseUimageHeader(hdr) {
  if (hdr.length < 64) return { ok: false, reason: "Short uImage header." };
  const magic = hdr.readUInt32BE(0);
  if (magic !== UIMAGE_MAGIC) return { ok: false, reason: "Missing uImage magic." };
  const hcrc = hdr.readUInt32BE(4);
  const copy = Buffer.from(hdr.subarray(0, 64));
  copy.fill(0, 4, 8);
  if ((crc32Update(0xffffffff, copy) ^ 0xffffffff) >>> 0 !== hcrc) {
    return { ok: false, reason: "uImage header CRC32 mismatch." };
  }
  return {
    ok: true,
    dsize: hdr.readUInt32BE(12),
    loadAddr: hdr.readUInt32BE(16),
    entryAddr: hdr.readUInt32BE(20),
    dcrc: hdr.readUInt32BE(24),
    os: hdr[28],
    arch: hdr[29],
    type: hdr[30],
    comp: hdr[31],
    ihName: parseAsciiZ(hdr.subarray(32, 64)),
  };
}

function verifyLzmaHeader(firstChunk, dsize) {
  if (dsize < 13 || firstChunk.length < 13) return "Short LZMA payload header.";
  const props = firstChunk[0];
  const dict = firstChunk.readUInt32LE(1);
  const uncomp = firstChunk.readBigUInt64LE(5);
  if (props >= 225 || dict < 4096 || dict > 16 * 1024 * 1024 ||
      uncomp === 0n || uncomp === 0xffffffffffffffffn || uncomp > MAX_UNCOMP_KERNEL) {
    return "Invalid LZMA payload header.";
  }
  return null;
}

function streamRangeCrc(fd, start, length, checkLzma, dsize) {
  const buf = Buffer.allocUnsafe(65536);
  let crc = 0xffffffff;
  let pos = start;
  let rem = length;
  let lzmaErr = null;
  while (rem > 0) {
    const want = Math.min(rem, buf.length);
    const n = fs.readSync(fd, buf, 0, want, pos);
    if (n <= 0) return { ok: false, reason: "Short read verifying uImage payload." };
    if (checkLzma && pos === start) lzmaErr = verifyLzmaHeader(buf.subarray(0, n), dsize);
    if (lzmaErr) return { ok: false, reason: lzmaErr };
    crc = crc32Update(crc, buf, 0, n);
    pos += n;
    rem -= n;
  }
  return { ok: true, crc: (crc ^ 0xffffffff) >>> 0 };
}

function verifyAllByteRange(fd, start, end, value) {
  const buf = Buffer.allocUnsafe(65536);
  let pos = start;
  while (pos < end) {
    const want = Math.min(end - pos, buf.length);
    const n = fs.readSync(fd, buf, 0, want, pos);
    if (n <= 0) return false;
    for (let i = 0; i < n; i++) if (buf[i] !== value) return false;
    pos += n;
  }
  return true;
}

/** Match #735's stock uImage checks, minus full LZMA1 decode (reported explicitly). */
function inspectStockUimageFile(filePath) {
  const expectedSize = STOCK_PARTITIONS[1].size;
  let fd;
  try {
    const st = fs.lstatSync(filePath);
    if (!st.isFile() || st.size !== expectedSize) {
      return { validStock: false, reason: `Expected ${expectedSize} bytes, got ${st.size}.` };
    }
    fd = fs.openSync(filePath, "r");
    const hdr = Buffer.alloc(64);
    if (fs.readSync(fd, hdr, 0, 64, 0) !== 64) {
      return { validStock: false, reason: "Short read on uImage header." };
    }
    if (hdr.readUInt32LE(0) === SQUASHFS_MAGIC) {
      return { validStock: false, reason: "SquashFS magic found in kernel slot." };
    }
    const parsed = parseUimageHeader(hdr);
    if (!parsed.ok) return { validStock: false, reason: parsed.reason };
    const base = {
      ihName: parsed.ihName,
      dsize: parsed.dsize,
      loadAddr: `0x${parsed.loadAddr.toString(16)}`,
      entryAddr: `0x${parsed.entryAddr.toString(16)}`,
      comp: parsed.comp,
    };
    if (parsed.dsize === 0 || 64 + parsed.dsize > expectedSize) {
      return { ...base, validStock: false, spansNextSlot: 64 + parsed.dsize > expectedSize, reason: "uImage payload exceeds single 960 KiB stock slot." };
    }
    if (parsed.os !== IH_OS_LINUX || parsed.arch !== IH_ARCH_MIPS || parsed.type !== IH_TYPE_KERNEL ||
        (parsed.comp !== IH_COMP_LZMA && parsed.comp !== IH_COMP_NONE)) {
      return { ...base, validStock: false, reason: "Unsupported uImage os/arch/type/compression." };
    }
    if (parsed.loadAddr !== STOCK_LOAD_ADDR) {
      return { ...base, validStock: false, reason: `uImage load address ${base.loadAddr} is not stock 0x80002000.` };
    }
    if (parsed.entryAddr < parsed.loadAddr) {
      return { ...base, validStock: false, reason: "uImage entry address precedes load address." };
    }
    if (/recovery|loader|k6s/i.test(parsed.ihName)) {
      return { ...base, validStock: false, reason: `uImage name '${parsed.ihName}' is not a stock kernel.` };
    }
    if (!verifyAllByteRange(fd, 64 + parsed.dsize, expectedSize, 0xff)) {
      return { ...base, validStock: false, reason: "Non-0xFF byte in stock uImage padding." };
    }
    const crc = streamRangeCrc(fd, 64, parsed.dsize, parsed.comp === IH_COMP_LZMA, parsed.dsize);
    if (!crc.ok) return { ...base, validStock: false, reason: crc.reason };
    if (crc.crc !== parsed.dcrc) return { ...base, validStock: false, reason: "uImage data CRC32 mismatch." };
    return { ...base, validStock: true, spansNextSlot: false, reason: null };
  } catch (err) {
    return { validStock: false, reason: err.message };
  } finally {
    if (fd !== undefined) fs.closeSync(fd);
  }
}

/** Detect a valid two-slot kernel spanning mtd1 and mtd2 (up to 1.875 MiB). */
function inspectTwoSlotSpanFile(mtd1Path, mtd2Path) {
  let fd1;
  let fd2;
  const slotSize = STOCK_PARTITIONS[1].size;
  try {
    const st1 = fs.lstatSync(mtd1Path);
    const st2 = fs.lstatSync(mtd2Path);
    if (!st1.isFile() || !st2.isFile() || st1.size !== slotSize || st2.size !== slotSize) {
      return { spansTwoSlots: false, validCrc: false };
    }
    fd1 = fs.openSync(mtd1Path, "r");
    fd2 = fs.openSync(mtd2Path, "r");
    const hdr = Buffer.alloc(64);
    if (fs.readSync(fd1, hdr, 0, 64, 0) !== 64) return { spansTwoSlots: false, validCrc: false };
    const parsed = parseUimageHeader(hdr);
    if (!parsed.ok) return { spansTwoSlots: false, validCrc: false };
    const totalLen = 64 + parsed.dsize;
    if (totalLen <= slotSize || totalLen > slotSize * 2) {
      return { spansTwoSlots: false, validCrc: false };
    }
    let crc = 0xffffffff;
    const buf = Buffer.allocUnsafe(65536);
    for (let pos = 64; pos < slotSize;) {
      const n = fs.readSync(fd1, buf, 0, Math.min(buf.length, slotSize - pos), pos);
      if (n <= 0) return { spansTwoSlots: true, validCrc: false, ihName: parsed.ihName, totalBytes: totalLen };
      if (pos === 64 && parsed.comp === IH_COMP_LZMA && verifyLzmaHeader(buf.subarray(0, n), parsed.dsize)) {
        return { spansTwoSlots: true, validCrc: false, ihName: parsed.ihName, totalBytes: totalLen };
      }
      crc = crc32Update(crc, buf, 0, n);
      pos += n;
    }
    const rem2 = totalLen - slotSize;
    for (let pos = 0; pos < rem2;) {
      const n = fs.readSync(fd2, buf, 0, Math.min(buf.length, rem2 - pos), pos);
      if (n <= 0) return { spansTwoSlots: true, validCrc: false, ihName: parsed.ihName, totalBytes: totalLen };
      crc = crc32Update(crc, buf, 0, n);
      pos += n;
    }
    const validCrc = ((crc ^ 0xffffffff) >>> 0) === parsed.dcrc;
    return {
      spansTwoSlots: true,
      validCrc,
      ihName: parsed.ihName,
      loadAddr: `0x${parsed.loadAddr.toString(16)}`,
      totalBytes: totalLen,
    };
  } catch {
    return { spansTwoSlots: false, validCrc: false };
  } finally {
    if (fd1 !== undefined) fs.closeSync(fd1);
    if (fd2 !== undefined) fs.closeSync(fd2);
  }
}

/** Match #735's stock SquashFS 4.0 LZMA root check (#719 consumes mtd3.bin directly). */
function inspectStockSquashfsFile(filePath) {
  const expectedSize = STOCK_PARTITIONS[3].size;
  let fd;
  try {
    const st = fs.lstatSync(filePath);
    if (!st.isFile() || st.size !== expectedSize) {
      return { validStock: false, reason: `Expected ${expectedSize} bytes, got ${st.size}.` };
    }
    fd = fs.openSync(filePath, "r");
    const sb = Buffer.alloc(96);
    if (fs.readSync(fd, sb, 0, 96, 0) !== 96) {
      return { validStock: false, reason: "Short read on SquashFS superblock." };
    }
    if (sb.readUInt32BE(0) === UIMAGE_MAGIC) {
      return { validStock: false, reason: "uImage magic found in root slot." };
    }
    const magic = sb.readUInt32LE(0);
    const comp = sb.readUInt16LE(20);
    const major = sb.readUInt16LE(28);
    const minor = sb.readUInt16LE(30);
    const bytesUsed = sb.readBigUInt64LE(40);
    if (magic !== SQUASHFS_MAGIC || major !== 4 || minor !== 0) {
      return { validStock: false, reason: "Invalid SquashFS 4.0 magic/version." };
    }
    if (comp !== SQUASHFS_COMP_LZMA) {
      return { validStock: false, reason: `Unsupported stock root SquashFS compression id ${comp}.` };
    }
    const align = (bytesUsed + 4095n) & ~4095n;
    if (bytesUsed < 96n || align > BigInt(expectedSize)) {
      return { validStock: false, reason: `SquashFS bytes_used ${bytesUsed} out of bounds for 4 MiB stock root.` };
    }
    if (!verifyAllByteRange(fd, Number(bytesUsed), Number(align), 0x00) ||
        !verifyAllByteRange(fd, Number(align), expectedSize, 0xff)) {
      return { validStock: false, reason: "Invalid stock SquashFS alignment/0xFF padding." };
    }
    return { validStock: true, comp, bytesUsed: Number(bytesUsed), reason: null };
  } catch (err) {
    return { validStock: false, reason: err.message };
  } finally {
    if (fd !== undefined) fs.closeSync(fd);
  }
}

function inspectStockJffs2File(filePath, expectedSize) {
  let fd;
  try {
    const st = fs.lstatSync(filePath);
    if (!st.isFile() || st.size !== expectedSize) {
      return { validStock: false, reason: `Expected ${expectedSize} bytes, got ${st.size}.` };
    }
    fd = fs.openSync(filePath, "r");
    const head = Buffer.alloc(4);
    if (fs.readSync(fd, head, 0, 4, 0) !== 4) {
      return { validStock: false, reason: "Short read on JFFS2 header." };
    }
    if (head.readUInt32BE(0) === UIMAGE_MAGIC || head.readUInt32LE(0) === SQUASHFS_MAGIC) {
      return { validStock: false, reason: "Kernel/SquashFS image found in JFFS2 slot." };
    }
    const okMagic = (head[0] === 0x19 && head[1] === 0x85) || (head[0] === 0xff && head[1] === 0xff);
    if (!okMagic) return { validStock: false, reason: "Invalid JFFS2 BE magic (expected 0x1985 or 0xFFFF)." };
    return { validStock: true, reason: null };
  } catch (err) {
    return { validStock: false, reason: err.message };
  } finally {
    if (fd !== undefined) fs.closeSync(fd);
  }
}

function parseTarOctal(buf) {
  let i = 0;
  while (i < buf.length && (buf[i] === 0x20 || buf[i] === 0x00)) i++;
  let val = 0n;
  let digits = 0;
  while (i < buf.length && buf[i] >= 0x30 && buf[i] <= 0x37) {
    val = (val << 3n) | BigInt(buf[i] - 0x30);
    digits++;
    i++;
  }
  while (i < buf.length && (buf[i] === 0x20 || buf[i] === 0x00)) i++;
  if (!digits || i !== buf.length || (buf[0] & 0x80) !== 0) return null;
  return val;
}

function isAllZero(buf) {
  for (let i = 0; i < buf.length; i++) if (buf[i] !== 0) return false;
  return true;
}

/** Strict streaming tar reader; returns counts only (never member names/contents). */
function inspectTarArchive(filePath) {
  let fd;
  try {
    const st = fs.lstatSync(filePath);
    if (!st.isFile() || st.size === 0 || (st.size % 512) !== 0) {
      return { valid: false, reason: "Tar archive is missing, empty, or not 512-byte aligned.", stats: null };
    }
    fd = fs.openSync(filePath, "r");
    const hdr = Buffer.alloc(512);
    let offset = 0;
    let sawEndMarker = false;
    const stats = { entryCount: 0, regularFiles: 0, directories: 0, symlinks: 0, otherEntries: 0 };

    while (offset < st.size) {
      if (offset + 512 > st.size || fs.readSync(fd, hdr, 0, 512, offset) !== 512) {
        return { valid: false, reason: "Truncated tar header.", stats };
      }
      if (isAllZero(hdr)) {
        if (offset + 1024 > st.size || fs.readSync(fd, hdr, 0, 512, offset + 512) !== 512 || !isAllZero(hdr)) {
          return { valid: false, reason: "Incomplete tar end-of-archive marker.", stats };
        }
        if (!verifyAllByteRange(fd, offset + 1024, st.size, 0x00)) {
          return { valid: false, reason: "Unexpected non-zero bytes after tar end-of-archive marker.", stats };
        }
        sawEndMarker = true;
        break;
      }
      const magic = hdr.subarray(257, 262).toString("latin1");
      if (magic !== "ustar" || (hdr[262] !== 0x00 && hdr[262] !== 0x20)) {
        return { valid: false, reason: "Tar archive header is not ustar format.", stats };
      }
      const storedCrc = parseTarOctal(hdr.subarray(148, 156));
      if (storedCrc === null) return { valid: false, reason: "Invalid tar header checksum field.", stats };
      let sum = 0;
      let ssum = 0;
      for (let i = 0; i < 512; i++) {
        const c = (i >= 148 && i < 156) ? 0x20 : hdr[i];
        sum += c;
        ssum += c > 127 ? c - 256 : c;
      }
      if (BigInt(sum) !== storedCrc && BigInt(ssum) !== storedCrc) {
        return { valid: false, reason: "Tar header checksum mismatch.", stats };
      }
      const size = parseTarOctal(hdr.subarray(124, 136));
      if (size === null || size > BigInt(st.size)) {
        return { valid: false, reason: "Invalid tar member size.", stats };
      }
      const typeflag = String.fromCharCode(hdr[156]);
      if (typeflag === "0" || typeflag === "\0") { stats.regularFiles++; stats.entryCount++; }
      else if (typeflag === "5") { stats.directories++; stats.entryCount++; }
      else if (typeflag === "2") { stats.symlinks++; stats.entryCount++; }
      else if (!"1xgLK".includes(typeflag)) { stats.otherEntries++; stats.entryCount++; }
      const padded = (size + 511n) & ~511n;
      const next = BigInt(offset + 512) + padded;
      if (next > BigInt(st.size)) {
        return { valid: false, reason: "Truncated tar member payload.", stats };
      }
      offset = Number(next);
    }

    if (!sawEndMarker) {
      return { valid: false, reason: "Truncated tar archive (missing end-of-archive marker).", stats };
    }
    if (stats.entryCount === 0) {
      return { valid: false, reason: "Tar archive contains no entries.", stats };
    }
    return { valid: true, reason: null, stats };
  } catch (err) {
    return { valid: false, reason: err.message, stats: null };
  } finally {
    if (fd !== undefined) fs.closeSync(fd);
  }
}

function classifyKnownHashes(mtd0Sha256, mtd3Sha256, knownMtd0 = KNOWN_MTD0_SHA256, knownMtd3 = KNOWN_MTD3_SHA256) {
  const m0 = mtd0Sha256
    ? { status: knownMtd0.includes(mtd0Sha256) ? "known" : "unsupported", actual: mtd0Sha256 }
    : { status: "unknown", actual: null };
  const m3 = mtd3Sha256
    ? { status: knownMtd3.includes(mtd3Sha256) ? "known-4.15.600" : "unsupported", actual: mtd3Sha256 }
    : { status: "unknown", actual: null };
  return { mtd0: m0, mtd3: m3 };
}

/**
 * Separate a verified capture from suitability for #735's /restore-stock,
 * which requires two stock kernels (not a two-slot image spanning mtd1+mtd2).
 */
function evaluateStockRestoreSuitability({
  backupDir,
  osrelease,
  captureVerified,
  partitionsMatchesStock,
  mtd0Sha256,
  mtd3Sha256,
  knownMtd0Sha256 = KNOWN_MTD0_SHA256,
  knownMtd3Sha256 = KNOWN_MTD3_SHA256,
}) {
  const knownHashes = classifyKnownHashes(mtd0Sha256, mtd3Sha256, knownMtd0Sha256, knownMtd3Sha256);
  const mtd1Inspection = inspectStockUimageFile(path.join(backupDir, "mtd1.bin"));
  const mtd2Inspection = inspectStockUimageFile(path.join(backupDir, "mtd2.bin"));
  const twoSlotSpan = inspectTwoSlotSpanFile(path.join(backupDir, "mtd1.bin"), path.join(backupDir, "mtd2.bin"));
  const mtd3Inspection = inspectStockSquashfsFile(path.join(backupDir, "mtd3.bin"));
  const mtd4Inspection = inspectStockJffs2File(path.join(backupDir, "mtd4.bin"), STOCK_PARTITIONS[4].size);
  const mtd5Inspection = inspectStockJffs2File(path.join(backupDir, "mtd5.bin"), STOCK_PARTITIONS[5].size);

  const isKernel618 = /^6\.18\b/.test(osrelease || "");
  const isKernelStock = /^2\.6\.31\b/.test(osrelease || "");
  let startingState = "indeterminate";
  if (twoSlotSpan.spansTwoSlots && twoSlotSpan.validCrc) startingState = "two-slot-6.18";
  else if (isKernelStock && mtd1Inspection.validStock && mtd2Inspection.validStock) startingState = "stock-2.6.31";

  const reasons = [];
  let notStock = false;
  if (twoSlotSpan.spansTwoSlots) {
    notStock = true;
    reasons.push("mtd1 contains a two-slot kernel spanning into mtd2 rather than two stock kernels required by #735 /restore-stock.");
  }
  if (isKernel618) {
    notStock = true;
    reasons.push(`Running kernel ${osrelease} is 6.18 (not stock 2.6.31); never treat this capture as a stock restore set.`);
  }
  if (!mtd1Inspection.validStock) {
    if (!twoSlotSpan.spansTwoSlots) reasons.push(`mtd1.bin is not a valid stock kernel: ${mtd1Inspection.reason}`);
    if (mtd1Inspection.spansNextSlot || /recovery|loader|k6s/i.test(mtd1Inspection.ihName || "")) notStock = true;
  }
  if (!mtd2Inspection.validStock) {
    if (!twoSlotSpan.spansTwoSlots) reasons.push(`mtd2.bin is not a valid stock kernel: ${mtd2Inspection.reason}`);
    if (/recovery|loader|k6s/i.test(mtd2Inspection.ihName || "")) notStock = true;
  }
  if (!isKernelStock && !isKernel618) reasons.push(`Kernel release '${osrelease || "unknown"}' is not confirmed stock 2.6.31.`);
  if (!partitionsMatchesStock) reasons.push("Partition map did not match the exact 16 MiB stock map.");
  if (!captureVerified) reasons.push("Capture is not fully verified.");
  if (knownHashes.mtd0.status !== "known") reasons.push(`mtd0 SHA-256 is ${knownHashes.mtd0.status} (not in the verified stock list).`);
  if (knownHashes.mtd3.status !== "known-4.15.600") reasons.push(`mtd3 SHA-256 is ${knownHashes.mtd3.status} (not verified 4.15.600 stock root).`);
  if (!mtd3Inspection.validStock) reasons.push(`mtd3.bin is not a valid stock SquashFS 4.0 LZMA root: ${mtd3Inspection.reason}`);
  if (!mtd4Inspection.validStock) reasons.push(`mtd4.bin failed stock JFFS2 check: ${mtd4Inspection.reason}`);
  if (!mtd5Inspection.validStock) reasons.push(`mtd5.bin failed stock JFFS2 check: ${mtd5Inspection.reason}`);

  const suitable = reasons.length === 0 && startingState === "stock-2.6.31";
  const status = suitable ? "stock-restore-candidate" : (notStock ? "not-stock-restore-set" : "indeterminate");
  return {
    startingState,
    knownHashes,
    stockRestoreSuitability: {
      suitable,
      status,
      reasons,
      lzmaFullDecodeChecked: false,
      mtd1Inspection,
      mtd2Inspection,
      twoSlotSpan,
      mtd3Inspection,
      mtd4Inspection,
      mtd5Inspection,
      note: "Full LZMA1 decompression of mtd1/mtd2 is not performed in Node; #735 /restore-stock re-verifies before writing. This module never authorizes flashing or restoring.",
    },
  };
}

function getTransport(options) {
  if (options.transport) return options.transport;
  const keyPath = options.keyPath || findHubKey();
  return createBinarySsh({
    host: options.host,
    keyPath,
    port: options.port,
    sshPath: options.sshPath,
    knownHosts: options.knownHosts,
  });
}

function parsePreflightOutput(rawText, busybox) {
  const sections = splitSections(rawText);
  const osrelease = sections.OSRELEASE || null;
  const version = sections.VERSION || null;
  const fwVersion = sections.FW_VERSION || null;
  const cmdline = sections.CMDLINE || null;
  const memory = parseMeminfo(sections.MEMINFO);
  const partitions = parseProcMtd(sections.MTD);
  const mounts = parseMounts(sections.MOUNTS);
  const mountedFreeSpace = parseDf(sections.DF, mounts);
  const writability = parseMtdFlags(sections.FLAGS);
  const mtdDevices = parseMtdDevices(sections.DEVICES);
  const shaCap = parseRemoteDigest(sections.CAP_SHA256, "sha256", "-") === EMPTY_SHA256;
  const md5Cap = parseRemoteDigest(sections.CAP_MD5, "md5", "-") === EMPTY_MD5;
  const tarCap = sections.CAP_TAR === "AVAILABLE";

  const blockingReasons = [];
  const indeterminateReasons = [];
  if (memory.status === "unsupported") blockingReasons.push(memory.reason);
  else if (memory.status === "unknown") indeterminateReasons.push(memory.reason);
  if (!partitions.matchesStock) blockingReasons.push(...partitions.reasons);
  if (writability.status === "read-only") {
    blockingReasons.push(`Running kernel marks mtd1 (${writability.mtd1}) or mtd5 (${writability.mtd5}) read-only.`);
  } else if (writability.status === "unknown") {
    indeterminateReasons.push(`MTD writability flags are unknown (mtd1=${writability.mtd1}, mtd5=${writability.mtd5}); cannot confirm writable without hardware flag evidence.`);
  }
  if (!shaCap && !md5Cap) indeterminateReasons.push("Neither sha256sum nor md5sum is available on the hub for independent checksum verification.");
  else if (!shaCap) indeterminateReasons.push("sha256sum is unavailable on the hub; falling back to remote md5sum plus local SHA-256.");
  if (!tarCap) indeterminateReasons.push("tar is unavailable on the hub or cannot archive all of /data; file-level /data backup cannot be captured.");
  if (!mountedFreeSpace.dfAvailable) indeterminateReasons.push("df -k is unavailable or produced no mounted filesystem space output.");

  let status = "ok";
  if (blockingReasons.length) status = "unsupported";
  else if (indeterminateReasons.length) status = "indeterminate";

  return {
    status,
    canCapture: memory.status === "ok" && partitions.matchesStock && writability.status !== "read-only",
    blockingReasons,
    indeterminateReasons,
    kernel: { osrelease, version, fwVersion, cmdline },
    memory,
    partitions,
    mounts,
    mountedFreeSpace,
    writability,
    mtdDevices,
    capabilities: { sha256sum: shaCap, md5sum: md5Cap, tar: tarCap, df: mountedFreeSpace.dfAvailable },
    hubBusybox: sections.TOOLS === "BUSYBOX" ? busybox : null, // null: the tools on PATH
  };
}

/**
 * Probe the hub and hand the result to `use`. When the hub's own tools fall
 * short, options.busyboxPath (a hub BusyBox on this computer) runs from hub
 * RAM instead and is deleted once `use` is done.
 */
async function withPreflight(transport, options, timeoutMs, use) {
  const probe = async (busybox) => {
    const { stdout } = await transport.exec(preflightCommand(busybox), { timeoutMs });
    return parsePreflightOutput(Buffer.from(stdout).toString("utf8"), busybox);
  };
  const preflight = await probe(HUB_BUSYBOX);
  const { sha256sum, tar, df } = preflight.capabilities;
  if (!options.busyboxPath || !preflight.canCapture || (sha256sum && tar && df)) return use(preflight);

  const body = fs.readFileSync(options.busyboxPath);
  const freeKb = preflight.memory.memAvailableKb ?? preflight.memory.memFreeKb;
  const ramDisk = preflight.mounts.some((m) => m.mountPoint === "/var/volatile" && /^(tmpfs|ramfs)$/.test(m.fsType));
  if (!ramDisk || freeKb * 1024 < body.length + UPLOAD_RAM_MARGIN_BYTES) {
    preflight.indeterminateReasons.push("The supplied BusyBox was not uploaded: /var/volatile is not a RAM disk, or the hub has too little free RAM.");
    return use(preflight);
  }
  // BusyBox takes the applet from its first argument only when its own name starts with "busybox".
  const remote = `/var/volatile/busybox-${crypto.randomBytes(8).toString("hex")}`;
  try {
    await transport.exec(`cat > ${remote} && chmod 700 ${remote}`, { input: body });
    return await use(await probe(remote));
  } finally {
    // This fails only when the hub is unreachable; a reboot then clears the copy.
    await transport.exec(`rm -f ${remote}`).catch(() => {});
  }
}

/** Run the Step 0 preflight probe over SSH. */
async function runPreflight(options) {
  return withPreflight(getTransport(options), options, options.timeoutMs || 30000, (preflight) => preflight);
}

function formatDateStamp(now = new Date()) {
  const y = String(now.getUTCFullYear()).padStart(4, "0");
  const m = String(now.getUTCMonth() + 1).padStart(2, "0");
  const d = String(now.getUTCDate()).padStart(2, "0");
  return `${y}-${m}-${d}`;
}

function createFreshBackupDir(baseDir, { label = "", now = new Date() } = {}) {
  fs.mkdirSync(baseDir, { recursive: true, mode: 0o700 });
  const safeLabel = label.replace(/[^a-zA-Z0-9._-]+/g, "-").replace(/^-+|-+$/g, "");
  const stem = `harmony-backup-${formatDateStamp(now)}${safeLabel ? `-${safeLabel}` : ""}`;
  for (let n = 1; n <= 1000; n++) {
    const candidate = path.join(baseDir, n === 1 ? stem : `${stem}-${n}`);
    try {
      fs.mkdirSync(candidate, { mode: 0o700 });
      return candidate;
    } catch (err) {
      if (err && err.code === "EEXIST") continue;
      throw err;
    }
  }
  throw new BackupError("Could not allocate a fresh backup directory without overwriting an existing one.");
}

async function readRemoteHash(transport, command, alg, expectedTarget, timeoutMs) {
  try {
    const { stdout, stderr } = await transport.exec(command, { timeoutMs });
    const digest = parseRemoteDigest(Buffer.from(stdout).toString("utf8"), alg, expectedTarget);
    return { digest, stderr: stderr || "", error: digest ? null : `Unparseable remote ${alg} output.` };
  } catch (err) {
    return { digest: null, stderr: "", error: err.message };
  }
}

/**
 * Logitech's engine rewrites DAILY_DIGEST, and so mtd4, every 120 s. Wait until it just has, so that everything that
 * needs mtd4 unchanged fits in before the next time. This only asks for the file's modification time.
 */
async function waitForDailyDigest(transport, tool, gateMs, pollMs) {
  let first;
  let last;
  for (const until = Date.now() + gateMs; Date.now() < until; await new Promise((r) => setTimeout(r, pollMs))) {
    const { stdout } = await transport.exec(`${tool}stat -c %Y ${DAILY_DIGEST}`, { timeoutMs: until - Date.now() });
    const mtime = Buffer.from(stdout).toString("utf8").trim();
    if (!/^\d+$/.test(mtime)) throw new BackupError("its modification time was unreadable.");
    first ??= mtime;
    if (mtime !== first && mtime === last) return; // rewritten, and the write is over
    last = mtime;
  }
  throw new BackupError(`no write was seen within ${gateMs / 1000} s.`);
}

function writeTextFile(filePath, content) {
  fs.writeFileSync(filePath, content, { encoding: "utf8", mode: 0o600, flag: "wx" });
}

function isSafeMtdPath(devicePath) {
  return typeof devicePath === "string" && /^\/dev\/mtd[0-6](?:ro)?$/.test(devicePath);
}

/**
 * Capture all 7 full MTD partitions + separate file-level /data tar into a
 * fresh dated folder without modifying the hub or overwriting prior backups.
 * options.quietGateMs limits the wait for DAILY_DIGEST; 0 turns it off.
 */
async function captureBackup(options) {
  const transport = getTransport(options);
  return withPreflight(transport, options, options.preflightTimeoutMs || 30000,
    (preflight) => captureWithPreflight(transport, preflight, options));
}

async function captureWithPreflight(transport, preflight, options) {
  const baseDir = options.baseDir || defaultBackupBaseDir();
  const timeoutMs = options.timeoutMs || 180000;
  const quietGateMs = options.quietGateMs ?? 180000;
  const now = options.now instanceof Date ? options.now : new Date();

  if (!preflight.canCapture) {
    return {
      ok: false,
      captureVerified: false,
      backupDir: null,
      preflight,
      startingState: "indeterminate",
      stockRestoreSuitability: {
        suitable: false,
        status: "indeterminate",
        reasons: preflight.blockingReasons.length ? preflight.blockingReasons : preflight.indeterminateReasons,
        lzmaFullDecodeChecked: false,
      },
      limitations: [ATOMIC_NOTICE, ...preflight.blockingReasons, ...preflight.indeterminateReasons],
      manifest: null,
    };
  }

  const backupDir = createFreshBackupDir(baseDir, { label: options.label || "", now });
  const remoteAlg = preflight.capabilities.sha256sum ? "sha256" : (preflight.capabilities.md5sum ? "md5" : null);
  const tool = preflight.hubBusybox ? `'${preflight.hubBusybox}' ` : "";
  const hashTool = remoteAlg === "sha256" ? `${tool}sha256sum` : (remoteAlg === "md5" ? `${tool}md5sum` : null);
  const limitations = [ATOMIC_NOTICE, ...preflight.indeterminateReasons];
  const partitions = [];
  let streamAborted = false;

  // mtd4 last, with /data right after it: the migrator hashes mtd4 once more when this is done, and a write before then
  // costs a new backup.
  for (const part of [...STOCK_PARTITIONS.filter((p) => p.dev !== "mtd4"), STOCK_PARTITIONS[4]]) {
    const devPath = preflight.mtdDevices[part.dev];
    const destPath = path.join(backupDir, part.file);
    const entry = {
      index: part.index,
      dev: part.dev,
      name: part.name,
      file: part.file,
      offset: part.offset,
      expectedBytes: part.size,
      actualBytes: 0,
      deviceRead: devPath || null,
      localSha256: null,
      localMd5: null,
      remoteAlgorithm: remoteAlg,
      remoteBefore: null,
      remoteAfter: null,
      ...(part.dev === "mtd4" ? { remoteAfterData: null } : {}),
      changedDuringCapture: false,
      verified: false,
      reason: null,
    };
    partitions[part.index] = entry;

    if (streamAborted) {
      entry.reason = "Skipped after an earlier stream failure.";
      continue;
    }

    if (!isSafeMtdPath(devPath)) {
      entry.reason = `No readable character device found for ${part.dev}.`;
      continue;
    }

    if (part.dev === "mtd4" && quietGateMs > 0) {
      await waitForDailyDigest(transport, tool, quietGateMs, options.quietGatePollMs ?? 1000).catch((err) => {
        limitations.push(`The capture was not timed to follow the hub's periodic ${DAILY_DIGEST} write: ${err.message}`);
      });
    }

    const before = hashTool ? await readRemoteHash(transport, `${hashTool} ${devPath}`, remoteAlg, devPath, timeoutMs) : null;
    if (before) entry.remoteBefore = before.digest;

    try {
      const streamed = await transport.streamToFile(`cat ${devPath}`, destPath, { timeoutMs });
      entry.actualBytes = streamed.bytes;
      entry.localSha256 = streamed.sha256;
      entry.localMd5 = streamed.md5;
    } catch (err) {
      entry.actualBytes = Number.isInteger(err.bytesWritten) ? err.bytesWritten : 0;
      entry.reason = `Stream failed for ${part.dev}: ${err.message}`;
      streamAborted = true;
      continue;
    }

    const after = hashTool ? await readRemoteHash(transport, `${hashTool} ${devPath}`, remoteAlg, devPath, timeoutMs) : null;
    if (after) entry.remoteAfter = after.digest;

    const localMatchVal = remoteAlg === "sha256" ? entry.localSha256 : entry.localMd5;
    if (entry.actualBytes !== part.size) {
      entry.reason = `Length mismatch on ${part.dev}: expected ${part.size} bytes, got ${entry.actualBytes}.`;
    } else if (!remoteAlg) {
      entry.reason = `No remote hash tool available to verify ${part.dev}.`;
    } else if (!entry.remoteBefore || !entry.remoteAfter) {
      entry.reason = `Remote ${remoteAlg} check failed for ${part.dev}.`;
    } else if (entry.remoteBefore !== entry.remoteAfter) {
      entry.changedDuringCapture = true;
      entry.reason = `${part.dev} changed during capture (remote ${remoteAlg} before != after).`;
    } else if (localMatchVal !== entry.remoteBefore) {
      entry.reason = `Local ${remoteAlg} does not match hub ${remoteAlg} for ${part.dev}.`;
    } else {
      entry.verified = true;
      writeTextFile(path.join(backupDir, `${part.dev}.remote-${remoteAlg}.txt`), `${entry.remoteAfter}  ${devPath}\n`);
    }
  }

  const dataBackup = {
    file: DATA_BACKUP_FILE,
    sourcePath: "/data",
    bytes: 0,
    localSha256: null,
    localMd5: null,
    remoteAlgorithm: remoteAlg,
    remoteHash: null,
    remoteTarExit: null,
    changedDuringCapture: false,
    archiveValid: false,
    archiveStats: null,
    verified: false,
    reason: null,
  };

  if (streamAborted) {
    dataBackup.reason = "Skipped after an earlier stream failure.";
  } else if (!preflight.capabilities.tar) {
    dataBackup.reason = "tar is unavailable on the hub; file-level /data backup was not captured.";
  } else {
    const tarDest = path.join(backupDir, DATA_BACKUP_FILE);
    try {
      const streamed = await transport.streamToFile(`${tool}tar -cf - -C /data .`, tarDest, { timeoutMs });
      dataBackup.bytes = streamed.bytes;
      dataBackup.localSha256 = streamed.sha256;
      dataBackup.localMd5 = streamed.md5;
      const tarWarnings = (streamed.stderr || "").split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
      const localTar = inspectTarArchive(tarDest);
      dataBackup.archiveValid = localTar.valid;
      dataBackup.archiveStats = localTar.stats;

      if (!localTar.valid) {
        dataBackup.reason = `File-level /data archive is incomplete or invalid: ${localTar.reason}`;
      } else if (tarWarnings.length) {
        dataBackup.reason = "Hub tar emitted warnings/errors during /data backup; archive cannot be claimed complete.";
      } else if (!remoteAlg) {
        dataBackup.reason = "No remote hash tool available to verify /data archive independently.";
      } else {
        const remote = await readRemoteHash(
          transport,
          `{ ${tool}tar -cf - -C /data . ; echo "@@TAR_EXIT=$?@@" >&2; } | ${hashTool}`,
          remoteAlg,
          "-",
          timeoutMs,
        );
        const exitInfo = parseTarExitStderr(remote.stderr);
        dataBackup.remoteTarExit = exitInfo.exitCode;
        dataBackup.remoteHash = remote.digest;
        const localVal = remoteAlg === "sha256" ? dataBackup.localSha256 : dataBackup.localMd5;
        if (!remote.digest || exitInfo.exitCode !== 0 || exitInfo.warnings.length) {
          dataBackup.reason = "Independent remote verification of /data tar failed.";
        } else if (remote.digest !== localVal) {
          dataBackup.changedDuringCapture = true;
          dataBackup.reason = `/data changed or tar output differed during capture (remote ${remoteAlg} != local ${remoteAlg}).`;
        } else {
          dataBackup.verified = true;
          writeTextFile(path.join(backupDir, `data-backup.remote-${remoteAlg}.txt`), `${remote.digest}  -\n`);
        }
      }
    } catch (err) {
      dataBackup.bytes = Number.isInteger(err.bytesWritten) ? err.bytesWritten : 0;
      dataBackup.reason = `Stream failed for /data archive: ${err.message}`;
    }
  }

  const mtd4 = partitions[4];
  if (mtd4?.verified && dataBackup.verified && hashTool && isSafeMtdPath(mtd4.deviceRead)) {
    const afterData = await readRemoteHash(transport, `${hashTool} ${mtd4.deviceRead}`, remoteAlg, mtd4.deviceRead, timeoutMs);
    mtd4.remoteAfterData = afterData.digest;
    const localMtd4Val = remoteAlg === "sha256" ? mtd4.localSha256 : mtd4.localMd5;
    if (!afterData.digest) {
      mtd4.verified = false;
      mtd4.reason = `Final remote ${remoteAlg} check for mtd4 after /data archive failed.`;
    } else if (afterData.digest !== mtd4.remoteBefore || afterData.digest !== localMtd4Val) {
      mtd4.verified = false;
      mtd4.changedDuringCapture = true;
      mtd4.reason = `mtd4 changed during capture (remote ${remoteAlg} after /data archive != before).`;
    }
  }

  for (const p of partitions) if (!p.verified && p.reason) limitations.push(p.reason);
  if (!dataBackup.verified && dataBackup.reason) limitations.push(dataBackup.reason);

  const captureVerified = partitions.length === 7 && partitions.every((p) => p.verified) && dataBackup.verified;
  const subMountsUnderData = preflight.mounts.filter((m) => m.mountPoint.startsWith("/data/"));
  if (subMountsUnderData.length) {
    limitations.push("One or more sub-mounts exist under /data/; file-level archive may include or cross them.");
  }

  const mtd0 = partitions[0];
  const mtd3 = partitions[3];
  const suitability = evaluateStockRestoreSuitability({
    backupDir,
    osrelease: preflight.kernel.osrelease,
    captureVerified,
    partitionsMatchesStock: preflight.partitions.matchesStock,
    mtd0Sha256: mtd0?.verified ? mtd0.localSha256 : null,
    mtd3Sha256: mtd3?.verified ? mtd3.localSha256 : null,
  });

  if (captureVerified) {
    const allFiles = [...partitions.map((p) => [p.file, p.localSha256, p.localMd5]), [dataBackup.file, dataBackup.localSha256, dataBackup.localMd5]];
    writeTextFile(path.join(backupDir, "SHA256SUMS.txt"), allFiles.map(([f, s]) => `${s}  ${f}\n`).join(""));
    writeTextFile(path.join(backupDir, "MD5_LOCAL.txt"), allFiles.map(([f, , m]) => `${m}  ${f}\n`).join(""));
  }

  const manifest = {
    schemaVersion: 1,
    createdAt: now.toISOString(),
    folderName: path.basename(backupDir),
    atomicSnapshot: false,
    limitations: [...new Set(limitations)],
    preflight,
    startingState: suitability.startingState,
    captureVerified,
    partitions,
    dataBackup,
    knownHashes: suitability.knownHashes,
    stockRestoreSuitability: suitability.stockRestoreSuitability,
  };
  writeTextFile(path.join(backupDir, "manifest.json"), `${JSON.stringify(manifest, null, 2)}\n`);

  const ok = captureVerified &&
    preflight.status === "ok" &&
    suitability.knownHashes.mtd0.status === "known" &&
    suitability.knownHashes.mtd3.status === "known-4.15.600";

  return {
    ok,
    captureVerified,
    backupDir,
    preflight,
    startingState: suitability.startingState,
    knownHashes: suitability.knownHashes,
    stockRestoreSuitability: suitability.stockRestoreSuitability,
    limitations: manifest.limitations,
    manifest,
  };
}

function hashFileSync(filePath) {
  let fd;
  try {
    const st = fs.lstatSync(filePath);
    if (!st.isFile()) return { ok: false, reason: `${path.basename(filePath)} is not a regular file.` };
    fd = fs.openSync(filePath, "r");
    const sha = crypto.createHash("sha256");
    const md5Hash = crypto.createHash("md5");
    const buf = Buffer.allocUnsafe(65536);
    let bytes = 0;
    while (true) {
      const n = fs.readSync(fd, buf, 0, buf.length, null);
      if (n <= 0) break;
      bytes += n;
      sha.update(buf.subarray(0, n));
      md5Hash.update(buf.subarray(0, n));
    }
    return { ok: true, bytes, sha256: sha.digest("hex"), md5: md5Hash.digest("hex") };
  } catch (err) {
    return { ok: false, reason: err.message };
  } finally {
    if (fd !== undefined) fs.closeSync(fd);
  }
}

function parseChecksumFile(filePath, expectedLen) {
  try {
    const st = fs.lstatSync(filePath);
    if (!st.isFile()) return { ok: false, map: null, reason: `${path.basename(filePath)} is not a regular file.` };
    const text = fs.readFileSync(filePath, "utf8");
    const map = new Map();
    for (const line of text.split(/\r?\n/)) {
      if (!line.trim()) continue;
      const m = new RegExp(`^([0-9a-f]{${expectedLen}})  (\\S+)$`).exec(line);
      if (!m || map.has(m[2])) return { ok: false, map: null, reason: `Malformed or duplicate entry in ${path.basename(filePath)}.` };
      map.set(m[2], m[1]);
    }
    return { ok: true, map, reason: null };
  } catch (err) {
    return { ok: false, map: null, reason: err.message };
  }
}

/** Recheck a saved Step 0 backup directory completely offline. */
function verifyLocalBackup(backupDir) {
  const errors = [];
  const manifestPath = path.join(backupDir, "manifest.json");
  let manifest;
  try {
    if (!fs.lstatSync(manifestPath).isFile()) {
      return { ok: false, verified: false, errors: ["manifest.json is not a regular file."], stockRestoreSuitability: null };
    }
    manifest = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
  } catch (err) {
    return { ok: false, verified: false, errors: [`Could not read manifest.json: ${err.message}`], stockRestoreSuitability: null };
  }
  if (!manifest || manifest.schemaVersion !== 1) {
    return { ok: false, verified: false, errors: ["Unsupported backup manifest schemaVersion."], stockRestoreSuitability: null };
  }
  if (manifest.captureVerified !== true) {
    errors.push("Manifest does not report a verified capture.");
  }

  const shaSums = parseChecksumFile(path.join(backupDir, "SHA256SUMS.txt"), 64);
  const md5Sums = parseChecksumFile(path.join(backupDir, "MD5_LOCAL.txt"), 32);
  if (!shaSums.ok) errors.push(shaSums.reason);
  if (!md5Sums.ok) errors.push(md5Sums.reason);

  const expectedNames = [...STOCK_PARTITIONS.map((p) => p.file), DATA_BACKUP_FILE];
  for (const [label, parsed] of [["SHA256SUMS.txt", shaSums], ["MD5_LOCAL.txt", md5Sums]]) {
    if (!parsed.ok) continue;
    if (parsed.map.size !== expectedNames.length || expectedNames.some((n) => !parsed.map.has(n))) {
      errors.push(`${label} must contain exactly mtd0.bin..mtd6.bin and ${DATA_BACKUP_FILE}.`);
    }
  }

  const actualHashes = new Map();
  for (let i = 0; i < STOCK_PARTITIONS.length; i++) {
    const part = STOCK_PARTITIONS[i];
    const rec = Array.isArray(manifest.partitions) ? manifest.partitions.find((p) => p.file === part.file) : null;
    const hashed = hashFileSync(path.join(backupDir, part.file));
    if (!rec || rec.verified !== true) errors.push(`Manifest entry for ${part.file} is missing or unverified.`);
    if (!hashed.ok) { errors.push(hashed.reason); continue; }
    if (hashed.bytes !== part.size) errors.push(`${part.file} size ${hashed.bytes} does not equal ${part.size}.`);
    if (rec && (hashed.sha256 !== rec.localSha256 || hashed.md5 !== rec.localMd5)) {
      errors.push(`${part.file} checksum does not match manifest.json.`);
    }
    if (shaSums.ok && shaSums.map.get(part.file) !== hashed.sha256) {
      errors.push(`${part.file} SHA-256 does not match SHA256SUMS.txt.`);
    }
    if (md5Sums.ok && md5Sums.map.get(part.file) !== hashed.md5) {
      errors.push(`${part.file} MD5 does not match MD5_LOCAL.txt.`);
    }
    if (rec && (rec.remoteAlgorithm === "sha256" || rec.remoteAlgorithm === "md5")) {
      const wantLen = rec.remoteAlgorithm === "sha256" ? 64 : 32;
      const localVal = rec.remoteAlgorithm === "sha256" ? hashed.sha256 : hashed.md5;
      const remoteText = (() => {
        try {
          const rp = path.join(backupDir, `${part.dev}.remote-${rec.remoteAlgorithm}.txt`);
          return fs.lstatSync(rp).isFile() ? fs.readFileSync(rp, "utf8") : "";
        } catch {
          return "";
        }
      })();
      const parsedRemote = isSafeMtdPath(rec.deviceRead)
        ? parseRemoteDigest(remoteText, rec.remoteAlgorithm, rec.deviceRead)
        : null;
      if (!parsedRemote || parsedRemote.length !== wantLen || parsedRemote !== rec.remoteBefore ||
          parsedRemote !== rec.remoteAfter || parsedRemote !== localVal ||
          (part.dev === "mtd4" && parsedRemote !== rec.remoteAfterData)) {
        errors.push(`${part.file} remote verification record is missing or mismatched.`);
      }
    } else {
      errors.push(`${part.file} lacks a recorded remote verification algorithm.`);
    }
    actualHashes.set(part.file, hashed);
  }

  const dataRec = manifest.dataBackup;
  const dataPath = path.join(backupDir, DATA_BACKUP_FILE);
  const dataHashed = hashFileSync(dataPath);
  if (!dataRec || dataRec.verified !== true) errors.push("Manifest entry for data-backup.tar is missing or unverified.");
  if (!dataHashed.ok) {
    errors.push(dataHashed.reason);
  } else {
    if (dataRec && (dataHashed.bytes !== dataRec.bytes || dataHashed.sha256 !== dataRec.localSha256 || dataHashed.md5 !== dataRec.localMd5)) {
      errors.push("data-backup.tar does not match manifest.json.");
    }
    if (shaSums.ok && shaSums.map.get(DATA_BACKUP_FILE) !== dataHashed.sha256) {
      errors.push("data-backup.tar SHA-256 does not match SHA256SUMS.txt.");
    }
    if (md5Sums.ok && md5Sums.map.get(DATA_BACKUP_FILE) !== dataHashed.md5) {
      errors.push("data-backup.tar MD5 does not match MD5_LOCAL.txt.");
    }
    if (dataRec && (dataRec.remoteAlgorithm === "sha256" || dataRec.remoteAlgorithm === "md5")) {
      const localVal = dataRec.remoteAlgorithm === "sha256" ? dataHashed.sha256 : dataHashed.md5;
      const remoteText = (() => {
        try {
          const rp = path.join(backupDir, `data-backup.remote-${dataRec.remoteAlgorithm}.txt`);
          return fs.lstatSync(rp).isFile() ? fs.readFileSync(rp, "utf8") : "";
        } catch {
          return "";
        }
      })();
      const parsedRemote = parseRemoteDigest(remoteText, dataRec.remoteAlgorithm, "-");
      if (!parsedRemote || parsedRemote !== dataRec.remoteHash || parsedRemote !== localVal || dataRec.remoteTarExit !== 0) {
        errors.push("data-backup.tar remote verification record is missing or mismatched.");
      }
    } else {
      errors.push("data-backup.tar lacks a recorded remote verification algorithm.");
    }
    const tarCheck = inspectTarArchive(dataPath);
    if (!tarCheck.valid) errors.push(`data-backup.tar failed local archive check: ${tarCheck.reason}`);
  }

  const verified = errors.length === 0;
  const suitability = evaluateStockRestoreSuitability({
    backupDir,
    osrelease: manifest.preflight?.kernel?.osrelease || null,
    captureVerified: verified,
    partitionsMatchesStock: Boolean(manifest.preflight?.partitions?.matchesStock),
    mtd0Sha256: actualHashes.get("mtd0.bin")?.sha256 || null,
    mtd3Sha256: actualHashes.get("mtd3.bin")?.sha256 || null,
  });

  if (manifest.startingState !== suitability.startingState ||
      manifest.stockRestoreSuitability?.suitable !== suitability.stockRestoreSuitability.suitable ||
      manifest.stockRestoreSuitability?.status !== suitability.stockRestoreSuitability.status) {
    errors.push("Manifest startingState or stockRestoreSuitability does not match the saved files.");
  }

  return {
    ok: errors.length === 0,
    verified: errors.length === 0,
    errors,
    startingState: suitability.startingState,
    knownHashes: suitability.knownHashes,
    stockRestoreSuitability: suitability.stockRestoreSuitability,
  };
}

module.exports = {
  STOCK_PARTITIONS,
  TOTAL_FLASH_BYTES,
  MIN_MEM_TOTAL_KB,
  KNOWN_MTD0_SHA256,
  KNOWN_MTD3_SHA256,
  BackupError,
  defaultBackupBaseDir,
  createBinarySsh,
  evaluateStockRestoreSuitability,
  runPreflight,
  captureBackup,
  verifyLocalBackup,
};
