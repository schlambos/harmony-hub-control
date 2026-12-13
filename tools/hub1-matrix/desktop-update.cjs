"use strict";

// One real desktop Update-path run for run_matrix.py --apply: the same
// readLocalHubZip + updateHub the desktop app uses, bound to a hub zip
// this script built from the repo payload. Prints updateHub's result as
// the last JSON line on stdout. Node only, no Electron.

const path = require("node:path");
const { readLocalHubZip, updateHub } = require(path.join(__dirname, "../../desktop/src/hub-update.js"));

async function main() {
  const [zipPath, host, keyPath] = process.argv.slice(2);
  if (!zipPath || !host || !keyPath) {
    throw new Error("usage: desktop-update.cjs <hub-zip> <host> <key-path>");
  }
  const payload = await readLocalHubZip(zipPath);
  const result = await updateHub({
    // CI's offline copy of the pinned build; the shipped app fetches it.
    dropbearBody: require("node:fs").readFileSync(
      path.join(__dirname, "../../payload/bin/dropbearmulti")),
    payload,
    host,
    keyPath,
    onStep: (text) => console.log(`step: ${text}`),
  });
  console.log(JSON.stringify({ ok: result.ok, alreadyCurrent: Boolean(result.alreadyCurrent), message: result.message }));
}

main().catch((err) => {
  console.log(JSON.stringify({ ok: false, error: err?.message || String(err) }));
  process.exitCode = 1;
});
