#!/usr/bin/env node
// src/layout-r-migrate.js from the command line, for offline validation and the
// bench. Not packaged with the app. Run the same command again to continue a move
// that stopped.
import { createRequire } from "node:module";
import { parseArgs } from "node:util";

const { migrateHub } = createRequire(import.meta.url)("../src/layout-r-migrate.js");

const USAGE = `Usage: node desktop/scripts/layout-r-migrate.mjs --host <hub> --release <folder> [options]

Moves a stock 2.6.31 hub to 3.0. This writes the hub's flash.

  --release <folder>        the release's files, SHA256SUMS.txt, melodious-update.json
                            and the unpacked hub zip
  --backups <folder>        where backups go (default: ~/Harmony Hub Backups)
  --migration <folder>      the backup or .migration folder to continue
  --key <file>              SSH private key (default: the newest ~/.ssh/harmony_owner_*)
  --public-key <file>       its public key (default: <key>.pub)
  --ssh-port <port>  --ssh <program>  --known-hosts <file>  --python <program>
  --recovery-host <address>  --recovery-port <port>
                            where recovery answers (default: 192.168.76.1 80)`;

const text = { type: "string" };
try {
  const { values: v } = parseArgs({
    options: {
      host: text, release: text, backups: text, migration: text, key: text, "public-key": text, "ssh-port": text, ssh: text,
      "known-hosts": text, python: text, "recovery-host": text, "recovery-port": text, help: { type: "boolean" },
    },
  });
  if (v.help || !v.host || !v.release) {
    console.log(USAGE);
    process.exitCode = v.help ? 0 : 2;
  } else {
    const port = (value) => (value === undefined ? undefined : Number(value));
    const { backupDir } = await migrateHub({
      host: v.host, releaseDir: v.release, backupBaseDir: v.backups, migrationDir: v.migration,
      keyPath: v.key, userPublicKeyPath: v["public-key"], port: port(v["ssh-port"]), sshPath: v.ssh,
      knownHosts: v["known-hosts"], pythonPath: v.python,
      recoveryHost: v["recovery-host"], recoveryPort: port(v["recovery-port"]),
      onStep: ({ step, status, text: line }) => console.log(step ? `[${step}] ${status}` : line),
    });
    console.log(`Done. The hub runs 3.0. Its backup is in ${backupDir}`);
  }
} catch (err) {
  console.error(`error: ${err.message}${err.code ? ` (${err.code})` : ""}`);
  process.exitCode = 1;
}
