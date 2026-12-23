#!/usr/bin/env node
// Build the strict seven-member ustar tar POST /restore-stock expects from a
// Step 0 backup folder (src/layout-r-backup.js). Offline only: reads the
// backup, writes <out> and <out>.sha256. Not packaged with the app.
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";

const { STOCK_PARTITIONS, verifyLocalBackup } = createRequire(import.meta.url)("../src/layout-r-backup.js");

const USAGE = `Usage: node desktop/scripts/make-restore-tar.mjs --backup <folder> --out <file.tar>

Packs a verified stock 2.6.31 backup folder into the flat seven-member
mtd0.bin..mtd6.bin ustar tar for POST /restore-stock, plus <file.tar>.sha256
holding the X-Sha256 value. Refuses unverified or non-stock backups and
never overwrites an existing output file.`;

function exists(p) {
  try {
    fs.lstatSync(p);
    return true;
  } catch {
    return false;
  }
}

// One deterministic ustar header: mode 0644, uid/gid/mtime zero, type '0'.
function tarHeader(name, size) {
  const h = Buffer.alloc(512);
  h.write(name, 0, "ascii");
  h.write("0000644\0", 100, "ascii");
  h.write("0000000\0", 108, "ascii");
  h.write("0000000\0", 116, "ascii");
  h.write(`${size.toString(8).padStart(11, "0")}\0`, 124, "ascii");
  h.write("00000000000\0", 136, "ascii");
  h.fill(0x20, 148, 156);
  h[156] = 0x30; // '0'
  h.write("ustar\0", 257, "ascii");
  h.write("00", 263, "ascii");
  let sum = 0;
  for (let i = 0; i < 512; i++) sum += h[i];
  h.write(`${sum.toString(8).padStart(6, "0")}\0 `, 148, "ascii");
  return h;
}

/**
 * Pack backupDir's mtd0.bin..mtd6.bin into outPath (+ outPath.sha256).
 * verifyBackup is injectable for tests; the CLI always uses verifyLocalBackup.
 * Returns { outPath, sha256Path, bytes, sha256 }. Throws on any refusal.
 */
export function makeRestoreTar({ backupDir, outPath, verifyBackup = verifyLocalBackup }) {
  if (typeof backupDir !== "string" || !backupDir) throw new Error("No backup folder given.");
  if (typeof outPath !== "string" || !outPath) throw new Error("No output tar path given.");

  const sha256Path = `${outPath}.sha256`;
  const tmpPath = `${outPath}.new`;
  for (const p of [outPath, sha256Path, tmpPath]) {
    if (exists(p)) throw new Error(`Refusing to overwrite existing file: ${p}`);
  }

  const check = verifyBackup(backupDir);
  if (!check || check.ok !== true) {
    const why = check?.errors?.length ? check.errors.join(" ") : "verification did not pass";
    throw new Error(`Backup failed verification: ${why}`);
  }
  if (check.startingState !== "stock-2.6.31") {
    throw new Error(
      `Backup starting state is ${check.startingState ?? "unknown"}, not stock-2.6.31; ` +
      "refusing to pack it as a stock restore set.");
  }
  const suitability = check.stockRestoreSuitability;
  if (!suitability || suitability.suitable !== true) {
    const why = suitability?.reasons?.length ? suitability.reasons.join(" ") : "not a stock restore candidate";
    throw new Error(`Backup is not suitable for stock restore (${suitability?.status ?? "unknown"}): ${why}`);
  }

  // Only the seven member names are ever opened; anything else in the folder
  // (manifest.json, data-backup.tar, .DS_Store, ._*) is ignored by construction.
  const members = STOCK_PARTITIONS.map((part) => {
    const filePath = path.join(backupDir, part.file);
    let st;
    try {
      st = fs.lstatSync(filePath);
    } catch {
      throw new Error(`Backup is missing ${part.file}.`);
    }
    if (!st.isFile()) throw new Error(`${part.file} is not a regular file.`);
    if (st.size !== part.size) {
      throw new Error(`${part.file} is ${st.size} bytes, expected exactly ${part.size}.`);
    }
    return { file: part.file, filePath, size: part.size };
  });

  const sha = crypto.createHash("sha256");
  let bytes = 0;
  let outFd;
  try {
    outFd = fs.openSync(tmpPath, "wx", 0o600);
    const write = (buf) => {
      let off = 0;
      while (off < buf.length) off += fs.writeSync(outFd, buf, off, buf.length - off, null);
      sha.update(buf);
      bytes += buf.length;
    };
    const chunk = Buffer.allocUnsafe(65536);
    for (const m of members) {
      write(tarHeader(m.file, m.size));
      const inFd = fs.openSync(m.filePath, "r");
      try {
        let copied = 0;
        for (;;) {
          const n = fs.readSync(inFd, chunk, 0, chunk.length, null);
          if (n <= 0) break;
          write(chunk.subarray(0, n));
          copied += n;
        }
        if (copied !== m.size) throw new Error(`${m.file} changed size while packing.`);
      } finally {
        fs.closeSync(inFd);
      }
      const pad = (512 - (m.size % 512)) % 512;
      if (pad) write(Buffer.alloc(pad));
    }
    write(Buffer.alloc(1024));
    fs.fsyncSync(outFd);
    fs.closeSync(outFd);
    outFd = undefined;
  } catch (err) {
    if (outFd !== undefined) fs.closeSync(outFd);
    fs.rmSync(tmpPath, { force: true });
    throw err;
  }

  const sha256 = sha.digest("hex");
  let linked = false;
  let shaCreated = false;
  try {
    fs.linkSync(tmpPath, outPath); // atomic; fails rather than overwriting
    linked = true;
    fs.unlinkSync(tmpPath);
    const shaFd = fs.openSync(sha256Path, "wx", 0o600);
    shaCreated = true;
    try {
      const line = Buffer.from(`${sha256}  ${path.basename(outPath)}\n`);
      let off = 0;
      while (off < line.length) off += fs.writeSync(shaFd, line, off, line.length - off, null);
      fs.fsyncSync(shaFd);
    } finally {
      fs.closeSync(shaFd);
    }
  } catch (err) {
    fs.rmSync(tmpPath, { force: true });
    if (linked) fs.rmSync(outPath, { force: true });
    if (shaCreated) fs.rmSync(sha256Path, { force: true });
    throw err;
  }

  return { outPath, sha256Path, bytes, sha256 };
}

let invokedDirectly = false;
try {
  invokedDirectly = Boolean(process.argv[1]) &&
    fs.realpathSync(fileURLToPath(import.meta.url)) === fs.realpathSync(path.resolve(process.argv[1]));
} catch {
  invokedDirectly = false;
}

if (invokedDirectly) {
  const text = { type: "string" };
  try {
    const { values: v } = parseArgs({
      options: { backup: text, out: text, help: { type: "boolean" } },
    });
    if (v.help || !v.backup || !v.out) {
      console.log(USAGE);
      process.exitCode = v.help ? 0 : 2;
    } else {
      const res = makeRestoreTar({ backupDir: v.backup, outPath: v.out });
      console.log(`tar: ${res.outPath}`);
      console.log(`bytes: ${res.bytes}`);
      console.log(`sha256: ${res.sha256}`);
    }
  } catch (err) {
    console.error(`error: ${err.message}${err.code ? ` (${err.code})` : ""}`);
    process.exitCode = 1;
  }
}
