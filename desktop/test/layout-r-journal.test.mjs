import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const {
  STEPS, JournalError, backupDirOf, lockJournal, logEvent, migrationDirFor, newJournal, readJournal, saveJournal,
} = require("../src/layout-r-journal.js");

function scratch(t) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "layout-r-journal-"));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  return dir;
}

const sample = () => newJournal({
  hub: { mtd6Sha256: "ab".repeat(32) },
  originalBackup: { folder: "harmony-backup-2026-12-22", manifestSha256: "cd".repeat(32) },
  dataBackup: { folder: "harmony-backup-2026-12-22", manifestSha256: "cd".repeat(32) },
  release: { version: "3.0.0", assets: {} },
  images: {},
});

test("the migration folder sits beside the backup, and a new journal has every step pending", () => {
  const backupDir = path.join("backups", "harmony-backup-2026-12-22");
  assert.equal(migrationDirFor(backupDir), `${backupDir}.migration`);
  assert.equal(path.dirname(migrationDirFor(backupDir)), path.dirname(backupDir));
  assert.equal(backupDirOf(migrationDirFor(backupDir)), backupDir);
  const journal = sample();
  assert.deepEqual(Object.keys(journal.steps), STEPS);
  assert.ok(Object.values(journal.steps).every((s) => s.status === "pending" && s.attempts === 0));
  assert.notEqual(journal.migrationId, sample().migrationId);
});

test("a journal is synced under another name, then renamed over the old one", (t) => {
  const dir = scratch(t);
  const file = path.join(dir, "journal.json");
  const journal = sample();
  saveJournal(dir, journal);
  assert.deepEqual(readJournal(dir), journal);
  assert.deepEqual(fs.readdirSync(dir), ["journal.json"]);
  if (process.platform !== "win32") assert.equal(fs.statSync(file).mode & 0o777, 0o600);

  const order = [];
  for (const name of ["fsyncSync", "renameSync"]) {
    const real = fs[name];
    t.mock.method(fs, name, (...args) => { order.push(name); return real(...args); });
  }
  journal.steps.loader.status = "started";
  saveJournal(dir, journal);
  assert.deepEqual(order, process.platform === "win32" ? ["fsyncSync", "renameSync"] : ["fsyncSync", "renameSync", "fsyncSync"]);
  assert.equal(readJournal(dir).steps.loader.status, "started");

  // A crash before the rename leaves the old journal whole.
  t.mock.method(fs, "renameSync", () => { throw new Error("power cut"); });
  journal.steps.loader.status = "done";
  assert.throws(() => saveJournal(dir, journal), /power cut/);
  assert.equal(readJournal(dir).steps.loader.status, "started");
});

test("a missing, cut or incomplete journal reads as none, and another version's is refused", (t) => {
  const dir = scratch(t);
  const file = path.join(dir, "journal.json");
  assert.equal(readJournal(dir), null);
  saveJournal(dir, sample());
  const whole = fs.readFileSync(file, "utf8");
  fs.writeFileSync(file, whole.slice(0, whole.length / 2));
  assert.equal(readJournal(dir), null);

  for (const spoil of [
    (j) => { delete j.steps.data; },
    (j) => { j.steps.root.status = "finished"; },
    (j) => { delete j.originalBackup.manifestSha256; },
    (j) => { delete j.hub; },
    (j) => { delete j.schemaVersion; },
  ]) {
    const journal = sample();
    spoil(journal);
    fs.writeFileSync(file, JSON.stringify(journal));
    assert.equal(readJournal(dir), null, String(spoil));
    assert.throws(() => saveJournal(dir, journal), JournalError, String(spoil));
  }
  fs.writeFileSync(file, JSON.stringify({ ...sample(), schemaVersion: 2 }));
  assert.throws(() => readJournal(dir), /another version/);
});

test("a second run is locked out until the first ends, and a crashed run's lock is taken over", (t) => {
  const dir = scratch(t);
  const lock = path.join(dir, "journal.lock");
  const release = lockJournal(dir);
  assert.equal(fs.readFileSync(lock, "utf8"), `${process.pid}\n`);
  assert.throws(() => lockJournal(dir), (err) => err instanceof JournalError && err.message.includes(lock));
  release();
  assert.equal(fs.existsSync(lock), false);
  lockJournal(dir)();

  const { pid } = spawnSync(process.execPath, ["-e", ""]); // has ended by now
  fs.writeFileSync(lock, `${pid}\n`);
  const again = lockJournal(dir);
  assert.equal(fs.readFileSync(lock, "utf8"), `${process.pid}\n`);
  again();

  fs.writeFileSync(lock, ""); // another run is just creating it
  assert.throws(() => lockJournal(dir), JournalError);
});

test("events are appended with a time", (t) => {
  const dir = scratch(t);
  logEvent(dir, "loader started");
  logEvent(dir, "loader done");
  assert.match(fs.readFileSync(path.join(dir, "events.log"), "utf8"), /^\S+Z loader started\n\S+Z loader done\n$/);
});
