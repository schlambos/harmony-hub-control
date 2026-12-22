"use strict";

// The record of one move from 2.6.31 to Layout R, kept beside its backup in
// <backup>.migration/: journal.json, journal.lock, events.log and work/.
// layout-r-migrate.js uses it to continue after a crash or a power cut. It holds
// hashes and paths, never a key's contents, and nothing here touches the backup.

const crypto = require("node:crypto");
const fs = require("node:fs");
const path = require("node:path");

const SCHEMA_VERSION = 1;
const SUFFIX = ".migration";
const STATUSES = ["pending", "started", "done"];
// In the order they run.
const STEPS = [
  "stage-recovery", "loader", "reboot", // SSH, on 2.6.31
  "recovery", "loader-r", "root", "data", "store", "core", "dongle", "stage2", // HTTP, in recovery
  "final-boot", "recovery-key", // on 3.0
];

class JournalError extends Error {}

const migrationDirFor = (backupDir) => `${backupDir}${SUFFIX}`;
const backupDirOf = (migrationDir) => migrationDir.slice(0, -SUFFIX.length);

function newJournal(fields) {
  return {
    schemaVersion: SCHEMA_VERSION,
    migrationId: crypto.randomUUID(),
    createdAt: new Date().toISOString(),
    ...fields,
    steps: Object.fromEntries(STEPS.map((name) => [name, { status: "pending", attempts: 0 }])),
  };
}

function isComplete(journal) {
  const text = (v) => typeof v === "string" && v !== "";
  const saved = (b) => text(b?.folder) && text(b?.manifestSha256);
  return journal?.schemaVersion === SCHEMA_VERSION && text(journal.migrationId) &&
    text(journal.hub?.mtd6Sha256) && saved(journal.originalBackup) && saved(journal.dataBackup) &&
    text(journal.release?.version) && Boolean(journal.release.assets) && Boolean(journal.images) &&
    STEPS.every((name) => STATUSES.includes(journal.steps?.[name]?.status));
}

/** The journal in `dir`, or null when it is missing or damaged: the hub and the backup can replace it. */
function readJournal(dir) {
  let journal;
  try {
    journal = JSON.parse(fs.readFileSync(path.join(dir, "journal.json"), "utf8"));
  } catch (err) {
    if (err instanceof SyntaxError || err.code === "ENOENT") return null;
    throw err;
  }
  if (Number.isInteger(journal?.schemaVersion) && journal.schemaVersion !== SCHEMA_VERSION) {
    throw new JournalError(`${dir} was written by another version of Melodious.`);
  }
  return isComplete(journal) ? journal : null;
}

/** Replace journal.json in one step, so a crash leaves either the old one or the new one. */
function saveJournal(dir, journal) {
  if (!isComplete(journal)) throw new JournalError("Refusing to save an incomplete migration journal.");
  const file = path.join(dir, "journal.json");
  const fd = fs.openSync(`${file}.new`, "w", 0o600);
  try {
    fs.writeFileSync(fd, `${JSON.stringify(journal, null, 2)}\n`);
    fs.fsyncSync(fd);
  } finally {
    fs.closeSync(fd);
  }
  fs.renameSync(`${file}.new`, file);
  if (process.platform === "win32") return; // Windows can't fsync a folder
  const dirFd = fs.openSync(dir, "r");
  try {
    fs.fsyncSync(dirFd);
  } finally {
    fs.closeSync(dirFd);
  }
}

function isRunning(pid) {
  try {
    process.kill(pid, 0);
    return true;
  } catch (err) {
    return err.code !== "ESRCH";
  }
}

/** Keep a second run out of `dir`. Returns the function that releases it. */
function lockJournal(dir) {
  const file = path.join(dir, "journal.lock");
  for (let stale = false; ; stale = true) {
    try {
      fs.writeFileSync(file, `${process.pid}\n`, { flag: "wx", mode: 0o600 });
      return () => fs.rmSync(file, { force: true });
    } catch (err) {
      if (err.code !== "EEXIST") throw err;
    }
    const pid = Number(fs.readFileSync(file, "utf8"));
    if (stale || !pid || isRunning(pid)) {
      throw new JournalError(`Melodious is already moving this hub. If no other copy is open, delete ${file} and try again.`);
    }
    fs.rmSync(file, { force: true }); // its owner crashed
  }
}

function logEvent(dir, text) {
  fs.appendFileSync(path.join(dir, "events.log"), `${new Date().toISOString()} ${text}\n`, { mode: 0o600 });
}

module.exports = {
  STEPS,
  SUFFIX,
  JournalError,
  backupDirOf,
  lockJournal,
  logEvent,
  migrationDirFor,
  newJournal,
  readJournal,
  saveJournal,
};
