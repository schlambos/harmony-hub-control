import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { SRC_FILES, SHELL_FILES } from "./e2e/packaged-files.mjs";

/* Runs in `npm test` (CI) without building a DMG: the packaged-app tests
   (test:dist / test:dist:win) compare app.asar against SRC_FILES and
   SHELL_FILES, so those lists must match what electron-builder actually
   packages — every file under desktop/src, plus the shell files
   bundle-shell.sh stages — or test:dist fails on a good build (as it did
   when src/plain-errors.js was missing from the list). */

const here = path.dirname(fileURLToPath(import.meta.url));
const desktopDir = path.join(here, "..");

function filesUnder(dir, prefix) {
  const out = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) out.push(...filesUnder(full, `${prefix}/${entry.name}`));
    else if (entry.isFile()) out.push(`${prefix}/${entry.name}`);
  }
  return out.sort();
}

function builderFilePatterns() {
  const yml = fs.readFileSync(path.join(desktopDir, "electron-builder.yml"), "utf8");
  const patterns = [];
  let inFiles = false;
  for (const line of yml.split("\n")) {
    if (/^files:\s*$/.test(line)) {
      inFiles = true;
      continue;
    }
    if (inFiles) {
      const item = line.match(/^\s+-\s*(\S+)\s*$/);
      if (item) patterns.push(item[1]);
      else if (line.trim() === "" || /^\s*#/.test(line)) continue;
      else break;
    }
  }
  return patterns;
}

test("packaged SRC_FILES matches desktop/src and the electron-builder files", () => {
  assert.deepEqual(builderFilePatterns(), ["package.json", "src/**/*", "build/shell/**/*"]);
  const onDisk = filesUnder(path.join(desktopDir, "src"), "src");
  assert.deepEqual([...SRC_FILES].sort(), onDisk);
});

test("packaged SHELL_FILES matches what bundle-shell.sh stages", () => {
  const script = fs.readFileSync(path.join(desktopDir, "scripts/bundle-shell.sh"), "utf8");
  const staged = [...script.matchAll(/cp\s+"[^"]*"\s+"\$OUT_DIR\/([^"]+)"/g)].map((m) => m[1]).sort();
  assert.deepEqual([...SHELL_FILES].sort(), staged);
});

test("both packaged-app tests use the shared file lists", () => {
  for (const name of ["packaged-e2e.mjs", "packaged-win-e2e.mjs"]) {
    const source = fs.readFileSync(path.join(here, "e2e", name), "utf8");
    assert.match(source, /from "\.\/packaged-files\.mjs"/, `${name} must import the shared lists`);
    assert.doesNotMatch(source, /const SRC_FILES =/, `${name} must not keep its own SRC_FILES`);
    assert.doesNotMatch(source, /const SHELL_FILES =/, `${name} must not keep its own SHELL_FILES`);
  }
});
