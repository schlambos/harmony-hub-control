import { execFileSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const { unzipCommand } = require("../../src/hub-update.js");

const md5 = (b) => crypto.createHash("md5").update(b).digest("hex");

/* Builders for the fake hub the update and wizard tests talk to. Every call
   makes new files under the directory it is given; nothing is shared between
   tests. `pinnedDropbear` is the offline Dropbear build a seeded hub has. */
export function createFakeHubEnv({ pinnedDropbear = null } = {}) {
  return {
    tmp() {
      return fs.mkdtempSync(path.join(fs.realpathSync(os.tmpdir()), "melodious-hubupdate-"));
    },

    /** The hub's files on disk: hub_id, MemFree, and optionally the kernel release, /proc/mtd and the Dropbear wiring. */
    seedHubRoot(hubRoot, { memFreeKb = 16384, osrelease = null, mtd = null, dropbear = false } = {}) {
      fs.mkdirSync(path.join(hubRoot, "data/codex"), { recursive: true });
      fs.mkdirSync(path.join(hubRoot, "proc"), { recursive: true });
      fs.writeFileSync(path.join(hubRoot, "data/codex/hub_id"), "1234\n");
      fs.writeFileSync(path.join(hubRoot, "proc/meminfo"), `MemFree: ${memFreeKb} kB\n`);
      if (osrelease !== null) {
        fs.mkdirSync(path.join(hubRoot, "proc/sys/kernel"), { recursive: true });
        fs.writeFileSync(path.join(hubRoot, "proc/sys/kernel/osrelease"), `${osrelease}\n`);
      }
      if (mtd !== null) {
        fs.writeFileSync(path.join(hubRoot, "proc/mtd"), mtd);
      }
      if (dropbear) {
        // The pinned build, as an installed Melodious hub has it. Dropbear is no
        // longer in the zip; an update only fetches it when this is not current.
        fs.mkdirSync(path.join(hubRoot, "data/codex/bin"), { recursive: true });
        fs.writeFileSync(path.join(hubRoot, "data/codex/bin/dropbearmulti"), pinnedDropbear, { mode: 0o755 });
        for (const name of ["dropbear", "dropbearkey"]) {
          fs.symlinkSync("dropbearmulti", path.join(hubRoot, `data/codex/bin/${name}`));
        }
      }
    },

    writeKey(dir) {
      const keyPath = path.join(dir, "key");
      fs.writeFileSync(keyPath, "fake-key\n");
      return keyPath;
    },

    /** A tiny md5sum stand-in for the fake hubs: `md5fake.cjs <real> <shown> [flip]`. */
    writeMd5Helper(dir) {
      const helper = path.join(dir, "md5fake.cjs");
      fs.writeFileSync(helper, [
        'const c = require("crypto"), f = require("fs");',
        'let d = c.createHash("md5").update(f.readFileSync(process.argv[2])).digest("hex");',
        'if (process.argv[4] === "flip") d = (d[0] === "0" ? "1" : "0") + d.slice(1);',
        'console.log(d + "  " + process.argv[3]);',
        "",
      ].join("\n"));
      return helper;
    },

    /** The /bin/sh fake ssh: logs the command when `log` is given, then runs the `case` lines in `cases`. */
    writeFakeSshScript(sshPath, cases, { log = null } = {}) {
      fs.writeFileSync(sshPath, [
        "#!/bin/sh",
        "shift $(( $# - 1 ))",
        "cmd=$1",
        ...(log === null ? [] : [`printf '%s\\n' "$cmd" >> "${log}"`]),
        "case \"$cmd\" in",
        ...cases,
        "esac",
      ].join("\n"), { mode: 0o755 });
    },

    /** The files of a hub zip under `top`, plus the payload/bin MANIFEST.txt. `files` maps rel to a Buffer. */
    writeHubTree(top, files, { badManifest = false } = {}) {
      let manifest = "";
      for (const [rel, body] of Object.entries(files)) {
        fs.mkdirSync(path.dirname(path.join(top, rel)), { recursive: true });
        fs.writeFileSync(path.join(top, rel), body);
        if (rel.startsWith("payload/bin/")) manifest += `${badManifest ? "0".repeat(32) : md5(body)}  ${path.basename(rel)}\n`;
      }
      fs.writeFileSync(path.join(top, "payload/bin/MANIFEST.txt"), manifest);
    },

    /** Zip the folder `top` (kept as the top-level folder of the archive) into `zip`. */
    zipFolder(top, zip) {
      const dir = path.dirname(top);
      if (process.platform === "win32") execFileSync(unzipCommand(zip, dir)[0], ["-a", "-c", "-f", zip, "-C", dir, path.basename(top)]);
      else if (process.platform === "linux") execFileSync("python3", ["-m", "zipfile", "-c", zip, top]);
      else execFileSync("/usr/bin/ditto", ["-c", "-k", "--keepParent", top, zip]);
    },
  };
}
